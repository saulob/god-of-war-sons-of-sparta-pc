// The Pit's native identifiers as both supported builds define them (scripts/pit_stats_sites.py verifies them). Wire ids
// are the game's own enum names in snake case, never translated labels.
export const PIT_BUILDS = ['CUSA57767-1.00', 'CUSA57767-1.01'];
// AgonyType, in the game's order (shown as Fear, Misery, Despair, Torment, Calamity, Pain, Dread, Anguish, Terror).
export const AGONY_IDS = ['health', 'magic', 'spirit', 'regeneration', 'explosion', 'health_drain', 'momentum', 'status_effect',
  'meter_gate'];
// The level the game saves for an Agony is its stack + 1; every Agony stacks 0..2 (PitAgonyMechanic MAX_STACK), so 1..3.
export const AGONY_LEVEL_MAX = 3;
// GambleChallengeType, in the game's order.
export const CHALLENGE_IDS = ['nocrates', 'floor_is_lava', 'vip', 'sky_high', 'rock_and_hard', 'goalie', 'pull',
  'every_breath_you_take', 'chug', 'eyes_up', 'fight_in_the_shade'];
// The challenges the shipped PitRoomsPool can place (Nocrates, Defender, Deadeye, Imbibe, Foresight); the other enum values
// have no scene, or no class at all, so a result naming one is not from this game.
export const REACHABLE_CHALLENGES = ['nocrates', 'goalie', 'pull', 'chug', 'eyes_up'];
// PermanentUpgradeType in the game's order, and the highest level each can be bought to (PitPermanentUpgradeData rows minus
// one; the types with no data cannot be bought, so any level but 0 is not this game's).
export const UPGRADE_MAX = [5, 5, 0, 0, 0, 3, 3, 0, 5, 0, 5, 0, 3, 1];
// The upgrades that change how fast a run can be cleared: rare gear odds, Grace of Agon and orb potency, and the Olpe refill.
// Prices and Blood Orbs (0, 8) only shape what a player can afford; Ashes and the retreat pedestal (10, 13) do not touch a clear.
export const CLEAR_UPGRADES = [1, 5, 6, 12];
export const ROOMS_MAX = 21;
// Far above what the native score constants can add in one run (main path 11,400 plus Agony points); refuses nonsense only.
export const SCORE_MAX = 10_000_000;
