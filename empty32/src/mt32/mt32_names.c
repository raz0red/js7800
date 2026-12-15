#include "mt32_names.h"

const char *const mt32_preset_names[128] = {
    /* group A */
    "Acou Piano 1", "Acou Piano 2", "Acou Piano 3", "Elec Piano 1", "Elec Piano 2", "Elec Piano 3", "Elec Piano 4", "Honkytonk",
    "Elec Org 1", "Elec Org 2", "Elec Org 3", "Elec Org 4", "Pipe Org 1", "Pipe Org 2", "Pipe Org 3", "Accordion",
    "Harpsi 1", "Harpsi 2", "Harpsi 3", "Clavi 1", "Clavi 2", "Clavi 3", "Celesta 1", "Celesta 2",
    "Syn Brass 1", "Syn Brass 2", "Syn Brass 3", "Syn Brass 4", "Syn Bass 1", "Syn Bass 2", "Syn Bass 3", "Syn Bass 4",
    "Fantasy", "Harmo Pan", "Chorale", "Glasses", "Soundtrack", "Atmosphere", "Warm Bell", "Funny Vox",
    "Echo Bell", "Ice Rain", "Oboe 2001", "Echo Pan", "Doctor Solo", "Schooldaze", "Bell Singer", "Square Wave",
    "Str Sect 1", "Str Sect 2", "Str Sect 3", "Pizzicato", "Violin 1", "Violin 2", "Cello 1", "Cello 2",
    "Contrabass", "Harp 1", "Harp 2", "Guitar 1", "Guitar 2", "Elec Gtr 1", "Elec Gtr 2", "Sitar",
    /* group B */
    "Acou Bass 1", "Acou Bass 2", "Elec Bass 1", "Elec Bass 2", "Slap Bass 1", "Slap Bass 2", "Fretless 1", "Fretless 2",
    "Flute 1", "Flute 2", "Piccolo 1", "Piccolo 2", "Recorder", "Pan Pipes", "Sax 1", "Sax 2",
    "Sax 3", "Sax 4", "Clarinet 1", "Clarinet 2", "Oboe", "Engl Horn", "Bassoon", "Harmonica",
    "Trumpet 1", "Trumpet 2", "Trombone 1", "Trombone 2", "Fr Horn 1", "Fr Horn 2", "Tuba", "Brs Sect 1",
    "Brs Sect 2", "Vibe 1", "Vibe 2", "Syn Mallet", "Wind Bell", "Glock", "Tube Bell", "Xylophone",
    "Marimba", "Koto", "Sho", "Shakuhachi", "Whistle 1", "Whistle 2", "Bottle Blow", "Breathpipe",
    "Timpani", "Melodic Tom", "Deep Snare", "Elec Perc 1", "Elec Perc 2", "Taiko", "Taiko Rim", "Cymbal",
    "Castanets", "Triangle", "Orche Hit", "Telephone", "Bird Tweet", "One Note Jam", "Water Bells", "Jungle Tune",
};

const char *const mt32_rhythm_names[30] = {
    "Acou BD", "Acou SD", "Acou Hi Tom", "Acou Mid Tom", "Acou Low Tom", "Elec SD", "Clsd Hi Hat",
    "Open Hi Hat 1", "Crash Cym", "Ride Cym", "Rim Shot", "Hand Clap", "Cowbell", "Mt High Conga",
    "High Conga", "Low Conga", "High Timbale", "Low Timbale", "High Bongo", "Low Bongo", "High Agogo",
    "Low Agogo", "Tambourine", "Claves", "Maracas", "Smba Whis L", "Smba Whis S", "Cabasa", "Quijada",
    "Open Hi Hat 2",
};

/* Key map for MIDI notes 24..87 from the manual's rhythm list (keys 35..75).
 * Indices refer to mt32_rhythm_names. */
#define BD 0
#define SD 1
#define HT 2
#define MT 3
#define LT 4
#define ES 5
#define CH 6
#define OH1 7
#define CC 8
#define RC 9
#define RS 10
#define HC 11
#define CB 12
#define MHC 13
#define HCG 14
#define LCG 15
#define HTB 16
#define LTB 17
#define HB 18
#define LB 19
#define HA 20
#define LA 21
#define TB 22
#define CL 23
#define MR 24
#define SWL 25
#define SWS 26
#define CA 27
#define QJ 28
#define OH2 29
#define __ 0xFF

const uint8_t mt32_rhythm_key_timbre[64] = {
    /* 24..34 */ __, __, __, __, __, __, __, __, __, __, __,
    /* 35 */ BD, BD, RS, SD, HC, ES, LT, CH, LT, OH2, MT, OH1, MT, HT, CC, RC,
    /* 51 */ RC, TB, CB, TB, CB, CB, CB, RC, RC, HB, LB, MHC, HCG, LCG, HTB, LTB,
    /* 67 */ HA, LA, CA, MR, SWS, SWL, QJ, __, CL, __,
    /* 77..87 */ __, __, __, __, __, __, __, __, __, __, __,
};
