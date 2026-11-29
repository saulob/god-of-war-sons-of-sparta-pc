// Pass Through Gates: which named objects are a gate, barrier or block the cheat may ignore, and the horizontal
// geometry that decides when a crossing has finished. Pure rules only: no game memory.
#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sos::gatepass {

enum class Family : int { NoPass, Gate, Barrier, Block, Collider };

struct NameSignal {
    Family family = Family::NoPass;
    bool plural = false;       // Gates, Blocks, Colliders: a container of several barriers
    bool collider_only = true; // no word but Collider / Colliders and numbers
    bool excluded = false;
    bool dropthrough = false;
};

inline bool WordIs(const char* word, size_t length, const char* expected) {
    const size_t size = std::strlen(expected);
    if (size != length) {
        return false;
    }
    for (size_t i = 0; i < size; ++i) {
        if (std::tolower(static_cast<unsigned char>(word[i])) != std::tolower(static_cast<unsigned char>(expected[i]))) {
            return false;
        }
    }
    return true;
}

inline bool WordEndsWith(const char* word, size_t length, const char* suffix) {
    const size_t size = std::strlen(suffix);
    if (length < size) {
        return false;
    }
    return WordIs(word + length - size, size, suffix);
}

inline bool GateWord(const char* word, size_t length) { return WordIs(word, length, "gate") || WordIs(word, length, "gates"); }

inline bool BarrierWord(const char* word, size_t length) {
    return WordIs(word, length, "barrier") || WordIs(word, length, "barriers");
}

inline bool BlockWord(const char* word, size_t length) {
    return WordIs(word, length, "block") || WordIs(word, length, "blocks") || WordIs(word, length, "blocking") ||
           WordEndsWith(word, length, "blocker") || WordEndsWith(word, length, "blockers");
}

// Collision geometry is never named Collider, so this word names a barrier even on an object that holds nothing else.
inline bool ColliderWord(const char* word, size_t length) {
    return WordIs(word, length, "collider") || WordIs(word, length, "colliders");
}

inline bool PluralWord(const char* word, size_t length) {
    return WordIs(word, length, "gates") || WordIs(word, length, "barriers") || WordIs(word, length, "blocks") ||
           WordEndsWith(word, length, "blockers") || WordIs(word, length, "colliders");
}

inline bool StructuralWord(const char* word, size_t length) {
    for (const char* kind : {"wall", "walls", "ceiling", "ceilings", "floor", "floors", "ramp", "ramps"}) {
        if (WordIs(word, length, kind)) {
            return true;
        }
    }
    return WordEndsWith(word, length, "ground") || WordEndsWith(word, length, "grounds");
}

// Words are split at separators, at lower-to-upper case changes and between letters and digits.
template <typename Visit> inline void ForEachWord(const char* name, Visit&& visit) {
    size_t start = 0, length = 0;
    for (size_t i = 0;; ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        const bool alphanumeric = std::isalnum(c) != 0;
        if (length > 0) {
            const auto previous = static_cast<unsigned char>(name[i - 1]);
            if (!alphanumeric || (std::islower(previous) && std::isupper(c)) ||
                (std::isdigit(previous) != 0) != (std::isdigit(c) != 0)) {
                visit(name + start, length);
                length = 0;
            }
        }
        if (c == '\0') {
            return;
        }
        if (alphanumeric && length++ == 0) {
            start = i;
        }
    }
}

inline NameSignal Signal(const char* name) {
    NameSignal signal;
    char lower[64];
    size_t used = 0;
    for (; name[used] != '\0' && used + 1 < sizeof(lower); ++used) {
        lower[used] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[used])));
    }
    lower[used] = '\0';
    signal.dropthrough = std::strstr(lower, "dropthrough") != nullptr;
    signal.excluded = signal.dropthrough || std::strstr(lower, "collision") != nullptr;
    ForEachWord(name, [&](const char* word, size_t length) {
        const Family family = GateWord(word, length)      ? Family::Gate
                              : BarrierWord(word, length) ? Family::Barrier
                              : BlockWord(word, length)   ? Family::Block
                              : ColliderWord(word, length)? Family::Collider
                                                          : Family::NoPass;
        if (family != Family::NoPass && (signal.family == Family::NoPass || family < signal.family)) {
            signal.family = family;
            signal.plural = PluralWord(word, length);
        }
        signal.collider_only = signal.collider_only &&
                               (family == Family::Collider || std::isdigit(static_cast<unsigned char>(word[0])) != 0);
        signal.excluded = signal.excluded || StructuralWord(word, length) || WordIs(word, length, "hazard") ||
                          WordIs(word, length, "hazards") || WordIs(word, length, "volume") || WordIs(word, length, "volumes");
    });
    return signal;
}

// RigidbodyType2D.Kinematic: a moving platform, whose collision must stay.
inline bool KinematicRejected(Family family, int body_type) {
    return (family == Family::Block || family == Family::Collider) && body_type == 1;
}

struct Span {
    float min, max;
};

inline Span Union(Span a, Span b) { return {b.min < a.min ? b.min : a.min, b.max > a.max ? b.max : a.max}; }

inline bool Overlaps(Span a, Span b) { return a.min <= b.max && b.min <= a.max; }

// Direction -1 is left, 1 is right. The clearance is how far past a gate edge the player must be.
inline bool Past(const Span& player, const Span& family, int direction, float clearance) {
    return direction < 0 ? player.max < family.min - clearance : player.min > family.max + clearance;
}

inline float Before(const Span& player, const Span& family, int direction) {
    return direction < 0 ? player.min - family.max : family.min - player.max;
}

} // namespace sos::gatepass
