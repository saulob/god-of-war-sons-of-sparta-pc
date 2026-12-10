// Fixed ids used by the optional session telemetry. The Pit has no character or track selection of its own in the
// reference flow, so the two native challenger slots and the single Pit challenge are the only values accepted.
export const COMPETITIONS = [{ id: 'pit', name: 'The Pit' }];

export const CHARACTERS = [
  { id: 0, key: 'challenger_one', name: 'Challenger One' },
  { id: 1, key: 'challenger_two', name: 'Challenger Two' },
];

export const TRACKS = [{ id: 0, map: 'PitofAgonies', name: 'The Pit of Agonies' }];

export const VALID_COMPETITIONS = new Set(COMPETITIONS.map((c) => c.id));
export const VALID_CHARACTERS = new Set(CHARACTERS.map((c) => c.id));
export const VALID_TRACKS = new Set(TRACKS.map((t) => t.id));

export const GAME_LABELS = {
  competitions: Object.fromEntries(COMPETITIONS.map((c) => [c.id, c.name])),
  characters: CHARACTERS.map((c) => c.name),
  tracks: TRACKS.map((t) => t.name),
};