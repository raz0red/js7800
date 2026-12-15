/* MT-32 PCM wave slot names (interface data: the names the manual's sound
 * list gives the 128 values of the "PCM wave number" parameter). Slots
 * 54..73 are the second set of drum hits ("#"), 74..118 are looped
 * sustains, 119..127 are rhythm loops. */
#include "mt32_names.h"

const char *const mt32_pcm_names[128] = {
    "Ac. Bass Drum", "Ac. Snare Drum", "El. Snare Drum", "Electric Tom", "Closed Hihat", "Open Hihat",
    "Crash Cymbal", "Crash Cymbal (loop)", "Ride cymbal", "Rim Shot", "Hand Clap", "Muted Conga",
    "Conga", "Bongo", "Cowbell", "Tambourine", "Agogo Bell", "Claves", "Timbale", "Cabasa",
    "Keypress", "Perc Organ", "Trombone", "Trumpet", "Breath Noise (loop)", "Clarinet", "Flute",
    "Pan Pipes", "Shakuhachi", "Alto Sax", "Baritone Sax", "Marimba", "Glockenspiel", "Xylophone",
    "Tubular Bells", "Fingered Bass", "Slap Bass", "Picked Bass (loop)", "Acoustic Bass", "Nylon Guitar",
    "Steel Guitar", "Pizzicato", "Harp", "Harpsichord (loop)", "Bow string", "Violin", "Timpani",
    "Orchestra Hit", "Flute", "Organ (loop)", "Bowed Glass (loop)", "Telephone", "Bowed Glass",
    "Reverse Cymbal", "Ac. Bass Drum #", "Ac. Snare Drum #", "El. Snare Drum #", "Ac. Tom #",
    "Closed Hihat #", "Open Hihat (loop) #", "Crash Cymbal #", "Crash Cymbal (loop) #", "Ride cymbal #",
    "Rim shot #", "Hand clap #", "Mute Conga #", "Conga #", "Bongo #", "Cowbell #", "Tambourine #",
    "Agogo #", "Claves #", "Timbale #", "Cabasa #", "Bass Drum (loop)", "Snare (loop)",
    "Acoustic Tom (loop)", "Electric Tom (loop)", "Hihat (loop)", "Crash Cymbal (loop)",
    "Ride cymbal (loop)", "Ride cymbal 2 (loop)", "Rim (loop)", "Hand clap (loop)", "Bongo (loop)",
    "Conga (loop)", "Muted conga (loop)", "Cowbell (loop)", "Tambourine (loop)", "Agogo (loop)",
    "Woodblock (loop)", "Timbales (loop)", "Maracas (loop)", "Sticks (loop)", "Perc Organ (loop)",
    "Trombone (loop)", "Trumpet (loop)", "Clarinet (loop)", "Piccolo (loop)", "Pan Pipe (loop)",
    "Breath Noise (loop)", "Alto Sax (loop)", "Baritone Sax (loop)", "Xylophone (loop)",
    "Glockenspiel (loop)", "Marimba (loop)", "Tubular Bells (loop)", "Fingered Bass (loop)",
    "Slap Bass (loop)", "Acoustic Bass (loop)", "Nylon Guitar (loop)", "Steel Guitar (loop)",
    "Pizzicato (loop)", "Harp (loop)", "Bowed string (loop)", "String Ensemble (loop)", "Timpani (loop)",
    "Orchestra Hit (loop)", "Flute (loop)", "Perc. loop 1", "Perc. loop 2", "Orch&Perc loop",
    "Wind&Perc loop", "Guitar & Bass loop", "Orchestra loop", "Perc. loop 3", "Bass & Perc. loop",
    "Bass & Snare loop",
};
