#pragma once
// Does the game's own state keep damage off a boss right now? Shared damage goes in by VaryStatCheatReq, which asks
// nothing. This reads, from the boss's SERVER actor, what a real hit is asked (build 4090, the check exe+0x23B8920
// of CommonDamageBuffProcessor): docs/research/jefes-inmunidad.md.
// shortcut: not read - a sequence's own IsInvincible and CharacterInfo's _invincibility (no reader found on 4090),
// and nothing is locked. Where the game asks more than the state (the action's time window, a character's
// exemption) this holds the damage back anyway.

#include <cstddef>
#include <cstdint>

namespace cdmp::boss {

inline constexpr char kDead[] = "it is dead";  // an array: one address, to compare by

namespace guard {

template <class Read>
struct Memory {
    Read& read;
    bool ok = true;  // every read so far
    template <class T>
    T get(uint64_t at) {
        T v{};
        if (!read(static_cast<uintptr_t>(at), &v, sizeof v)) ok = false, v = T{};
        return v;
    }
    uint64_t ptr(uint64_t at) { return get<uint64_t>(at); }
    uint8_t u8(uint64_t at) { return get<uint8_t>(at); }
    uint32_t u32(uint64_t at) { return get<uint32_t>(at); }
};

// The server's actor of this key (exe+0x2EDBC10); its table is keyed by the key's low 20 bits. 0: not found.
template <class M>
uint64_t server_actor(M& m, uint64_t exe, uint32_t key) {
    const uint64_t manager = m.ptr(m.ptr(exe + 0x70AAAC8) + 0x50);
    if (m.ptr(manager) != exe + 0x60E2B08) return 0;  // ServerActorManager
    const uint32_t id = key & 0xFFFFF, buckets = m.u32(manager + 0x98);
    if (!buckets || buckets > (1u << 24)) return 0;
    const uint64_t bucket = m.ptr(manager + 0xA8) + uint64_t{id % buckets} * 0x100;
    const uint32_t count = m.u32(bucket);
    for (uint32_t i = 0; i < count && i < 31; ++i) {
        if (m.u32(bucket + 8 + i * 8) != id) continue;
        const uint64_t node = m.ptr(m.ptr(manager + 0xB0) + uint64_t{m.u32(bucket + 0xC + i * 8)} * 8);
        if (m.u32(node + 4) != id) return 0;
        const uint64_t actor = m.ptr(node + 8);
        return m.u32(actor + 0x60) == key ? actor : 0;
    }
    return 0;
}

// A buff's data (exe+0x2529E20), by its skill or its buff id and level. 0, or a failed read: not known. A table
// record not loaded at the moment is one: the game loads it, we do not.
template <class M>
uint64_t buff_data(M& m, uint64_t exe, uint64_t buff) {
    const auto record = [&](uint64_t table_at, uint32_t id) -> uint64_t {
        const uint64_t table = m.ptr(exe + table_at);
        if (id >= m.u32(table + 0x20)) return 0;
        return m.ptr(m.ptr(table + 0x18) + uint64_t{id} * 0x30 + 0x20);
    };
    const uint64_t index = m.u32(buff + 0x134);
    if (const auto skill = m.template get<uint16_t>(buff + 0xEA); skill != 0xFFFF) {
        return m.ptr(m.ptr(record(0x70B3E38, skill) + 0x20) + index * 16 + 8);
    }
    const auto id = m.template get<uint16_t>(buff + 0xE8);
    if (id == 0xFFFF) return 0;
    const uint64_t rec = record(0x70AB1C8, id);
    const auto level = m.template get<int32_t>(buff + 0x144);
    if (level < 1 || level > m.template get<int32_t>(rec + 0x20)) return 0;
    return m.ptr(m.ptr(m.ptr(rec + 0x30) + static_cast<uint64_t>(level - 1) * 16) + index * 8);
}

}  // namespace guard

// nullptr: nothing read keeps damage off it. Otherwise why, also when it cannot be read.
// `read`: bool(uintptr_t address, void* out, size_t bytes), false when it cannot. `exe`: the game module.
template <class Read>
const char* protection(Read&& read, uint64_t exe, uint32_t key) {
    constexpr const char* kUnknown = "its state cannot be read";
    guard::Memory<Read> m{read};
    const uint64_t actor = guard::server_actor(m, exe, key);
    if (!actor || !m.ok) return kUnknown;
    const uint8_t type = m.u8(m.ptr(actor + 0x88) + 1);
    const uint64_t components = m.ptr(actor + 0x68), status = m.ptr(components + 0x20);
    if (m.u8(status + 0x293)) return kDead;
    if (m.u8(status + 0x296)) return "it cannot be targeted";

    // ImmuneBuffData (type 0x24) of kind 4, all damage. The game's list here holds immune buffs only.
    const uint64_t buffs = m.ptr(components + 0xF0), list = m.ptr(buffs + 0x80);
    const uint32_t n = m.u32(buffs + 0x88);
    if (!m.ok || n > 256) return kUnknown;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t data = guard::buff_data(m, exe, list + uint64_t{i} * 0x150);
        if (m.u8(data + 8) != 0x24) return kUnknown;
        const uint8_t kind = m.u8(data + 0x98);
        if (!m.ok) return kUnknown;
        if (kind == 4) return "it is immune (a buff)";
    }
    if (type == 7 && (key & 0x40000000)) return "it is immune (its kind)";

    // Invincibility of its action (exe+0xB3D54E0): a mark of level 3 or more, or an event of type 1 and that level
    // in what either of its two layers plays.
    if (type == 1 || (type >= 3 && type <= 9 && type != 7)) {
        const uint64_t control = m.ptr(components + 0x40), state = m.ptr(control + 0x48);
        const uint64_t marks = m.ptr(state + 0x1A8);
        const uint32_t count = m.u32(state + 0x1B0);
        if (!m.ok || count > 256) return kUnknown;
        for (uint32_t i = 0; i < count; ++i) {
            if (m.u8(marks + uint64_t{i} * 8 + 4) >= 3) return "it is invincible (a mark on it)";
        }
        const uint64_t owner = m.ptr(state), layers = m.ptr(m.ptr(owner + 0x68) + 0x40);
        for (uint32_t slot = 0; slot < 2 && m.ok; ++slot) {
            const uint64_t layer = m.ptr(layers + 0x88 + slot * 8);
            const uint64_t node = layer ? m.ptr(layer + 0x18) : 0;
            const uint64_t data = node ? m.ptr(node + 0x28) : 0;
            if (!data) continue;  // the layer plays nothing
            const uint64_t events = m.ptr(node + 0x38) + m.template get<uint16_t>(data + 0x84);
            const uint32_t total = m.u8(data + 0x86);
            for (uint32_t i = 0; i < total && m.ok; ++i) {
                const uint64_t event = events + uint64_t{i} * 36;
                if (m.u32(event + 8) == 1 && m.u8(event + 0x16) >= 3) return "it is invincible (its action)";
            }
        }
    }
    return m.ok ? nullptr : kUnknown;
}

}  // namespace cdmp::boss
