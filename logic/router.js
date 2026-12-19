// =========================================================
// 1. CENTRAL ROUTING MAP (Edit your note assignments here)
// Map MIDI note names (e.g. "C1") or numbers (36) to a Track ID (1–16)
// =========================================================
const NOTE_ROUTING = {
  "C1":  1,
  "C#1": 1,
  "D1":  2,
  "D#1": 2,
  "E1":  3,
  "F1":  4,
  // Add as many notes as needed...
};

// =========================================================
// 2. TRACK SELECTOR UI (Set this per track in the plugin UI)
// =========================================================
var PluginParameters = [
  {
    name: "This Track ID",
    type: "menu",
    valueStrings: [
      "Track 1", "Track 2", "Track 3", "Track 4",
      "Track 5", "Track 6", "Track 7", "Track 8",
      "Track 9", "Track 10", "Track 11", "Track 12",
      "Track 13", "Track 14", "Track 15", "Track 16"
    ],
    defaultValue: 0
  }
];

// =========================================================
// 3. FILTERING LOGIC (Do not need to edit)
// =========================================================
const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

function midiToName(pitch) {
  // Logic Pro standard: MIDI 60 = C3, MIDI 36 = C1
  const octave = Math.floor(pitch / 12) - 2;
  return NOTE_NAMES[pitch % 12] + octave;
}

function HandleMIDI(event) {
  // Always let NoteOff and CC/pitchbend through so loops never hang
  if (!(event instanceof NoteOn) || event.velocity === 0) {
    event.send();
    return;
  }

  const currentTrackID = GetParameter("This Track ID") + 1;
  const noteName = midiToName(event.pitch);

  // Check by note name first (e.g. "C1"), then by raw MIDI number (e.g. 36)
  const targetTrack = NOTE_ROUTING[noteName] ?? NOTE_ROUTING[event.pitch];

  if (targetTrack === currentTrackID) {
    event.send();
  }
}
