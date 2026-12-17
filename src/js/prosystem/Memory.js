// ----------------------------------------------------------------------------
//   ___  ___  ___  ___       ___  ____  ___  _  _
//  /__/ /__/ /  / /__  /__/ /__    /   /_   / |/ /
// /    / \  /__/ ___/ ___/ ___/   /   /__  /    /  emulator
//
// ----------------------------------------------------------------------------
// Copyright 2005 Greg Stanton
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program; if not, write to the Free Software
// Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
// ----------------------------------------------------------------------------
// Memory.cpp
// ----------------------------------------------------------------------------

import * as Xm from "./Xm.js"
import * as Empty32 from "./Empty32.js"
import * as Arm from "./Arm.js"
import * as Pokey from "./Pokey.js"
import * as Cartridge from "./Cartridge.js"
import * as Riot from "./Riot.js"
import * as Tia from "./Tia.js"
import * as Bios from "./Bios.js"
import * as Events from "../events.js"

var pokey_SetRegister = Pokey.SetRegister;
var pokey_GetRegister = Pokey.GetRegister;
var tia_SetRegister = Tia.SetRegister;
var riot_SetDRB = Riot.SetDRB
var riot_SetDRA = Riot.SetDRA
var riot_SetTimer = Riot.SetTimer
var xm_IsPokeyEnabled = Xm.IsPokeyEnabled;
var xm_IsMemEnabled = Xm.IsMemEnabled;
var xm_IsYmEnabled = Xm.IsYmEnabled;
var xm_Read = Xm.Read;
var xm_Write = Xm.Write;

var highScoreCartEnabled = false;
var highScoreCallback = null;

var INPTCTRL = 1;
var INPT0 = 8;
var INPT1 = 9;
var INPT2 = 10;
var INPT3 = 11;
var INPT4 = 12;
var INPT5 = 13;
var AUDC0 = 21;
var AUDC1 = 22;
var AUDF0 = 23;
var AUDF1 = 24;
var AUDV0 = 25;
var AUDV1 = 26;
var WSYNC = 36;
// banksets changes
var MSTAT = 40;
// banksets changes
var DPPH  = 44;
var SWCHA = 640;
var SWCHB = 642;
var INTIM = 644;
var INTFLG = 645;
var TIM1T = 660;
var TIM8T = 661;
var TIM64T = 662;
var T1024T = 663;

//#define MEMORY_SIZE 65536 (from header)
var MEMORY_SIZE = 65536;
var MEMORY_SOUPER_EXRAM_SIZE = 32768;

//byte memory_ram[MEMORY_SIZE] = {0};
var memory_ram = new Array(MEMORY_SIZE);

//byte memory_rom[MEMORY_SIZE] = {0};
var memory_rom = new Array(MEMORY_SIZE);

// banksets changes
var maria_memory_ram = new Array(MEMORY_SIZE);

var memory_souper_ram = new Array(MEMORY_SOUPER_EXRAM_SIZE);


//int hs_sram_write_count = 0; // Debug, number of writes to High Score SRAM
//var hs_sram_write_count = 0; // Debug, number of writes to High Score SRAM

/** Shadow of Cartridge */
var cartridge_pokey = false;
var cartridge_pokey450 = false;

// banksets changes
var cartridge_pokey800 = false;
var cartridge_pokey_write_only = false;
var cartridge_banksets = false;
var cartridge_halt_banked_ram = false;
var cartridge_mirror_ram = false;

var cartridge_flags = 0;
var cartridge_xm = false;
var cartridge_type = 0;

var lock = false;

var maria_read = false;

// CPU bus timing. TIA and RIOT (I/O and RAM) accesses stretch their bus cycle
// from 4 to 6 MARIA clocks; ProSystem adds 2 clocks per counted access.
var slow_accesses = 0;
// Last byte driven onto the data bus. Undriven TIA read bits float to it.
var last_bus = 0;
// The RIOT timer was already brought up to the end of the current instruction
var riot_synced = false;
// Cycles of the instruction being executed (set by ProSystem)
var cpu_cycles_fn = null;
// MARIA register write hook (set by ProSystem)
var maria_write_fn = null;

// Bits driven by TIA reads ($00-$0F); the rest float to the last bus value.
// $00-$07 (collisions on the 2600) drive D7/D6, INPT0-5 drive D7.
var TIA_READ_DRIVEN = [
  0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0x80, 0xC0,
  0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00, 0x00
];

// TIA and MARIA repeat at $0100, $0200 and $0300.
function memory_FoldMirror(address) {
  return (address < 0x400 && (address & 0xC0) == 0) ? (address & 0x3F) : address;
}

// RIOT registers repeat every 8 bytes through $0280-$02FF when read.
function memory_FoldRiotRead(address) {
  return (address >= 0x280 && address < 0x300) ? (0x280 | (address & 7)) : address;
}

function memory_IsSlow(address) {
  return address < 0x20 ||                          // TIA (after mirror folding)
    (address >= 0x280 && address < 0x300) ||        // RIOT I/O
    (address >= 0x480 && address < 0x500);          // RIOT RAM
}

// The RIOT is accessed at the end of the instruction: bring its timer there first.
function memory_SyncRiot() {
  if (!riot_synced) {
    riot_synced = true;
    if (cpu_cycles_fn) {
      Riot.UpdateTimer(cpu_cycles_fn());
    }
  }
}

function BeginInstruction() {
  slow_accesses = 0;
  riot_synced = false;
}

// Returns whether the RIOT timer already covers the instruction's cycles.
function EndInstruction() {
  var synced = riot_synced;
  riot_synced = false;
  return synced;
}

function GetSlowAccesses() {
  return slow_accesses;
}

function SetCpuCyclesSource(fn) {
  cpu_cycles_fn = fn;
}

function SetMariaWriteHook(fn) {
  maria_write_fn = fn;
}

// ----------------------------------------------------------------------------
// Reset
// ----------------------------------------------------------------------------
function memory_Reset() {
  //uint index;
  var index;
  for (index = 0; index < MEMORY_SIZE; index++) {
    memory_ram[index] = 0;
    // banksets changes
    maria_memory_ram[index] = 0;
    memory_rom[index] = 1;
  }
  for (index = 0; index < 16384; index++) {
    memory_rom[index] = 0;
  }
  // Cartridge space the cartridge doesn't populate reads $FF
  for (index = 16384; index < MEMORY_SIZE; index++) {
    memory_ram[index] = 0xFF;
  }

  // Debug, reset write count to High Score SRAM
  //hs_sram_write_count = 0;

  // banksets changes
  lock = false;
}

// ----------------------------------------------------------------------------
// Read
// ----------------------------------------------------------------------------
function _memory_Read(address) {
  if (maria_read && Arm.IsWindow(address)) {
    return Arm.ReadWindow(address);
  }
  // EMPTY-32: $0410-$0413
  if ((address & 0xfffe) == 0x0414 && Arm.IsEnabled()) {
    return Arm.Read(address);
  }
  if ((address & 0xfffc) == 0x0410 && Empty32.IsEnabled()) {
    return Empty32.Read(address);
  }
  //byte tmp_byte;
  var tmp_byte;

  if (cartridge_xm &&
      ((address >= 0x0470 && address < 0x0480) ||
        (xm_IsPokeyEnabled() && (address >= 0x0450 && address < 0x0470)) ||
        (xm_IsMemEnabled() && (address >= 0x4000 && address < 0x8000)) ||
        (xm_IsYmEnabled() && (address >= 0x0460 && address <= 0x0461)))) {
    return xm_Read(address);
  }

  // banksets changes (pokey@800)
  if (!cartridge_pokey_write_only) {
    if (cartridge_pokey && (
      (!cartridge_pokey450 && !cartridge_pokey800 && (address >= 0x4000 && address <= 0x400f)) ||
      (cartridge_pokey800 && (address >= 0x0800 && address < 0x0820)) ||
      (cartridge_pokey450 && (address >= 0x0450 && address < 0x0470)))) {
      return pokey_GetRegister(
        cartridge_pokey800 ? 0x4000 + (address - 0x0800) :
          cartridge_pokey450 ? 0x4000 + (address - 0x0450) :
            address);
    }
  }

  // Maria registers.
  // banksets changes
  if ((address >= 0x20 && address <= 0x3F) && (address != MSTAT)) {
    return 0;
  }

  switch (address) {
    case INTIM:
    case INTIM | 0x2:
      return Riot.ReadIntim();
      break;
    case INTFLG:
    case INTFLG | 0x2:
      return Riot.ReadIntflg();
      break;
    default:

      if (Cartridge.GetType() === Cartridge.CARTRIDGE_TYPE_SOUPER && address >= 0x4000 && address < 0x8000)
        return memory_souper_ram[memory_souper_GetRamAddress(address)];

      // banksets changes
      if (maria_read && cartridge_banksets) {
        if (cartridge_halt_banked_ram && (address >= 16384 && address <= 32767)) {
          return maria_memory_ram[address];
        }
        if(cartridge_type === Cartridge.CARTRIDGE_TYPE_NORMAL || cartridge_type === Cartridge.CARTRIDGE_TYPE_NORMAL_RAM) {
          if (address >= Cartridge.GetBanksetsBegin() && address <= Cartridge.GetBanksetsEnd()) {
            return maria_memory_ram[address];
          }
        } else {
          if (cartridge_type == Cartridge.CARTRIDGE_TYPE_SUPERCART_ROM &&
              address >= 16384 && address <= 32767) {
            return maria_memory_ram[address];
          }
          if (address >= 32768 && address <= 49151) {
            return maria_memory_ram[address];
          }
          if (address >= 49152 && address <= 65535) {
            return maria_memory_ram[address];
          }
        }
      }
      return memory_ram[address];
      break;
  }
}

//byte memory_Read(word address) {
function memory_Read(address) {
  address = memory_FoldRiotRead(memory_FoldMirror(address));
  if (memory_IsSlow(address)) {
    slow_accesses++;
  }
  if (address == INTIM || address == (INTIM | 0x2) ||
      address == INTFLG || address == (INTFLG | 0x2)) {
    memory_SyncRiot();
  }
  var data = memory_ReadBus(address);
  if (data < 0) {
    console.error("Less than zero memory read: %d %d", address, data);
  }
  return data;
}

// A read as seen on the data bus (CPU or MARIA DMA), without CPU timing side
// effects. Undriven TIA bits float to the last value on the bus.
function memory_ReadBus(address) {
  address = memory_FoldRiotRead(memory_FoldMirror(address));
  var data;
  if (address < 0x20) {
    // TIA: registers decode 4 address bits and drive only some data bits
    var reg = address & 0x0F;
    var mask = TIA_READ_DRIVEN[reg];
    data = (memory_ram[reg] & mask) | (last_bus & ~mask & 0xFF);
  } else {
    data = _memory_Read(address);
  }
  last_bus = data;
  return data;
}

function SetLastBus(data) {
  last_bus = data;
}

//byte memory_Read(word address) {
  // banksets changes
function memory_ReadMaria(address) {
  maria_read = true;
  var data = _memory_Read(address);
  maria_read = false;
  if (data < 0) {
    console.error("Less than zero memory read: %d %d", address, data);
  }
  return data;
}

// ----------------------------------------------------------------------------
// Write
// ----------------------------------------------------------------------------
//void memory_Write(word address, byte data) {
function memory_Write(address, data) {
  if (data < 0) {
    console.error("Less than zero memory write: %d %d", address, data);
  }
  address = memory_FoldMirror(address);
  if (memory_IsSlow(address)) {
    slow_accesses++;
  }
  last_bus = data;
  if (address >= 0x20 && address < 0x40) {
    // MARIA: color/CTRL writes catch the racing beam up first
    if (maria_write_fn) maria_write_fn(address, data);
  } else if (address >= TIM1T && address <= (T1024T | 0x8)) {
    memory_SyncRiot();
  }

  if ((address & 0xfffe) == 0x0414 && Arm.IsEnabled()) {
    Arm.Write(address, data);
    return;
  }

  if ((address & 0xfffc) == 0x0410 && Empty32.IsEnabled()) {
    Empty32.Write(address, data);
    return;
  }

  if (cartridge_xm &&
      ((address >= 0x0470 && address < 0x0480) ||
        (xm_IsPokeyEnabled() && (address >= 0x0450 && address < 0x0470)) ||
        (xm_IsMemEnabled() && (address >= 0x4000 && address < 0x8000)) ||
        (xm_IsYmEnabled() && (address >= 0x0460 && address <= 0x0461)))) {
    xm_Write(address, data);
    return;
  }

  // banksets changes (pokey@800)
  if (cartridge_pokey && (
      (!cartridge_pokey450 && !cartridge_pokey800 && (address >= 0x4000 && address <= 0x400f)) ||
      (cartridge_pokey800 && (address >= 0x0800 && address < 0x0820)) ||
      (cartridge_pokey450 && (address >= 0x0450 && address < 0x0470)))) {
        pokey_SetRegister(
          cartridge_pokey800 ? 0x4000 + (address - 0x0800) :
            cartridge_pokey450 ? 0x4000 + (address - 0x0450) :
              address, data);
    return;
  }

  // Nothing responds here: writes go nowhere (and reads stay 0)
  if ((address >= 0x0240 && address < 0x0280) ||
      (address >= 0x0340 && address < 0x0480) ||
      (address >= 0x0500 && address < 0x1000) ||
      (!highScoreCartEnabled && address >= 0x1000 && address < 0x1800)) {
    return;
  }

  if (!memory_rom[address] || (cartridge_halt_banked_ram && (address >= 49152 && address <= 65535))) {

    // Track writes to high score SRAM
    if (highScoreCartEnabled && ((address >= 0x1000) && (address <= 0x17FF))) {
      //hs_sram_write_count++;
      if (highScoreCallback) {
        highScoreCallback.write(address, data);
      }
    }

    // INPTCTRL
    // banksets changes
    // Diagnosed by RevEng
    // Multiple addresses are used to set INPTCTRL
    // Lock Mode needs to be set
    if (address >= 0 && address <= 0xf) {
      if (!lock) {
        if (data & 1) {
          lock = true;
          console.log("Lock: " + data);
        }
        if ((data & 4) && Cartridge.IsLoaded()) {
          // Cartridge.RestoreFromTmp(Bios.Size(), memory_ram, memory_rom);
          if (!Cartridge.IsStored()) {
            Cartridge.Store();
          }
        }
        else if (!(data & 4) && Bios.IsEnabled()) {
          // Cartridge.SaveToTmp(Bios.Size(), memory_ram, memory_rom);
          Bios.Store();
        }
      }
    } else {
      switch (address) {
        case WSYNC:
            //memory_ram[WSYNC] = true;
            memory_ram[WSYNC] = 1;
          break;
        case INPT0:
        case INPT1:
        case INPT2:
        case INPT3:
        case INPT4:
        case INPT5:
        case MSTAT: // MSTAT is read-only
          break;
        case AUDC0:
          tia_SetRegister(AUDC0, data);
          break;
        case AUDC1:
          tia_SetRegister(AUDC1, data);
          break;
        case AUDF0:
          tia_SetRegister(AUDF0, data);
          break;
        case AUDF1:
          tia_SetRegister(AUDF1, data);
          break;
        case AUDV0:
          tia_SetRegister(AUDV0, data);
          break;
        case AUDV1:
          tia_SetRegister(AUDV1, data);
          break;

        case SWCHB:
          /*gdement:  Writing here actually writes to DRB inside the RIOT chip.
        This value only indirectly affects output of SWCHB.*/
          riot_SetDRB(data);
          break;

        case SWCHA:
          riot_SetDRA(data);
          break;
        case TIM1T:
        case TIM1T | 0x8:
          riot_SetTimer(TIM1T, data);
          break;
        case TIM8T:
        case TIM8T | 0x8:
          riot_SetTimer(TIM8T, data);
          break;
        case TIM64T:
        case TIM64T | 0x8:
          riot_SetTimer(TIM64T, data);
          break;
        case T1024T:
        case T1024T | 0x8:
          riot_SetTimer(T1024T, data);
          break;
        default:
          if (Cartridge.GetType() == Cartridge.CARTRIDGE_TYPE_SOUPER && address >= 0x4000 && address < 0x8000)
          {
            memory_souper_ram[memory_souper_GetRamAddress(address)] = data;
            break;
          }

          // banksets changes
          if (cartridge_halt_banked_ram && (address >= 49152 && address <= 65535)) {
            //console.log(16384 + (address - 49152) + ", " + data);
            maria_memory_ram[16384 + (address - 49152)] = data;
          } else {
            memory_ram[address] = data;
            if (cartridge_mirror_ram && address >= 0x4000 && address < 0x8000) {
              // Mirror RAM: A8 isn't decoded, so both pages of the pair change
              memory_ram[address ^ 0x100] = data;
            }
            if (address >= 8256 && address <= 8447) {
              memory_ram[address - 8192] = data;
            }
            else if (address >= 8512 && address <= 8703) {  // banksets changes (8703)
              memory_ram[address - 8192] = data;
            }
            else if (address >= 64 && address <= 255) {
              memory_ram[address + 8192] = data;
            }
            else if (address >= 320 && address <= 511) {
              memory_ram[address + 8192] = data;
            }
            // banksets changes
            else if (address >= 10240 && address <= 12287) {
              memory_ram[address - 2048] = data;
            }
            // banksets changes
            else if (address >= 8192 && address <= 10239) {
              memory_ram[address + 2048] = data;
            }
          }
          break;
      }
    }
  }
  else {
    Cartridge.Write(address, data);
  }
}

// ----------------------------------------------------------------------------
// WriteROM
// ----------------------------------------------------------------------------
//memory_WriteROM = function(word address, uint size, const byte* data) {
function memory_WriteROM(address, size, data, offset) {
  var write_to_maria = false;
  var maria_offset = 0;

  // banksets changes
  if (cartridge_banksets) {
    var type = Cartridge.GetType();
    if(type === Cartridge.CARTRIDGE_TYPE_NORMAL || type === Cartridge.CARTRIDGE_TYPE_NORMAL_RAM) {
      maria_offset = size;
      Cartridge.SetBanksetsBegin(address);
      Cartridge.SetBanksetsEnd(address + size - 1);
      write_to_maria = true;
    } else if (address === 32768 || address === 49152 ||
        (type === Cartridge.CARTRIDGE_TYPE_SUPERCART_ROM && address === 16384)) {
      maria_offset = Cartridge.GetSize() >> 1;  // Maria's half: the second half of the image
      write_to_maria = true;
    }
  }

  //if((address + size) <= MEMORY_SIZE && data != NULL) {
  if ((address + size) <= MEMORY_SIZE && data != null) {
    //for(uint index = 0; index < size; index++) {
    for (var index = 0; index < size; index++) {
      //memory_ram[address + index] = data[index];
      memory_ram[address + index] = data[index + offset];
      memory_rom[address + index] = 1;
      if (write_to_maria) {
        // banksets changes
        maria_memory_ram[address + index] = data[index + offset + maria_offset]
      }
    }
  }
}

// ----------------------------------------------------------------------------
// ClearROM
// ----------------------------------------------------------------------------
//void memory_ClearROM(word address, uint size) {
function memory_ClearROM(address, size) {
  if ((address + size) <= MEMORY_SIZE) {
    //for(uint index = 0; index < size; index++) {
    for (var index = 0; index < size; index++) {
      memory_ram[address + index] = 0;
      memory_rom[address + index] = 0;
      // banksets changes
      if (cartridge_halt_banked_ram && address === 16384) {
        maria_memory_ram[address + index] = 0;
      }
    }
  }
}

function memory_souper_GetRamAddress(address)
{
  var page = (address - 0x4000) >> 12;
  if ((Cartridge.GetSouperMode() & Cartridge.CARTRIDGE_SOUPER_MODE_EXS) != 0)
  {
    if (address >= 0x6000 && address < 0x7000)
      page = Cartridge.SouperRamBank[0];
    else if (address >= 0x7000 && address < 0x8000)
      page = Cartridge.SouperRamBank[1];
  }
  return (address & 0x0fff) | (page << 12);
}

function OnCartridgeLoaded() {
  cartridge_pokey = Cartridge.IsPokeyEnabled();
  cartridge_pokey450 = Cartridge.IsPokey450Enabled();
  cartridge_pokey800 = Cartridge.IsPokey800Enabled();
  cartridge_xm = Cartridge.IsXmEnabled();
  cartridge_flags = Cartridge.GetFlags();
  cartridge_pokey_write_only = Cartridge.IsPokeyWriteOnly();
  cartridge_banksets = Cartridge.IsBanksets();
  cartridge_halt_banked_ram = Cartridge.IsHaltBankedRam();
  cartridge_mirror_ram = Cartridge.IsMirrorRam();
  cartridge_type = Cartridge.GetType();
}

Events.addListener(
  new Events.Listener("onCartridgeLoaded", OnCartridgeLoaded));

Events.addListener(
  new Events.Listener("onHighScoreCartLoaded",
  function(loaded) {
    highScoreCartEnabled = loaded;
  }
));

Events.addListener(
  new Events.Listener("highScoreCallbackChanged",
  function (hsCallback) {
    highScoreCallback = hsCallback;
  }
));

export {
  memory_ClearROM as ClearROM,
  BeginInstruction,
  memory_ReadBus as ReadBus,
  memory_FoldMirror as FoldMirror,
  memory_IsSlow as IsSlow,
  SetLastBus,
  EndInstruction,
  GetSlowAccesses,
  SetCpuCyclesSource,
  SetMariaWriteHook,
  memory_WriteROM as WriteROM,
  memory_Write as Write,
  memory_Read as Read,
  memory_ReadMaria as ReadMaria,
  memory_Reset as Reset,
  memory_ram as ram,
  memory_rom as rom,
  maria_memory_ram as mariaRam,
  memory_souper_ram as SouperRam
}
