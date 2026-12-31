// Tokens, security descriptors and access checks.
#include "token.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>

#include "../boot.hpp"
#include "../log.hpp"
#include "../syscall.hpp"
#include "../ke.hpp"
#include "../vm.hpp"
#include "../win32k/session.hpp"

namespace pn {

namespace {

constexpr u32 kFirstPrivilege = 2, kLastPrivilege = 36;  // SeCreateTokenPrivilege .. SeDelegateSession...
constexpr u64 kAllPrivileges = (2ull << kLastPrivilege) - (1ull << kFirstPrivilege);
// Enabled from the start: SeChangeNotify, SeImpersonate, SeCreateGlobal.
constexpr u64 kDefaultEnabled = 1ull << 23 | 1ull << 29 | 1ull << 30;

std::atomic<u64> g_luid{0x10000};
u64 next_luid() { return (static_cast<u64>(getpid()) << 24) + g_luid++; }

std::mutex g_mu;
std::shared_ptr<Token> g_token;

u64 users_logon();

u64 logon_id(Account a) {
    switch (a) {
        case Account::System: return 0x3E7;
        case Account::LocalService: return 0x3E5;
        case Account::NetworkService: return 0x3E4;
        case Account::Anonymous: return 0x3E6;
        default: return users_logon();
    }
}

std::shared_ptr<Token> token_of(Call& c, u64 h, NTSTATUS& s) {
    s = st::SUCCESS;
    switch (static_cast<int64_t>(h)) {
        case -4: return process_token();  // NtCurrentProcessToken
        case -5:                          // NtCurrentThreadToken
            if (!c.th || !c.th->token) s = st::NO_TOKEN;
            return c.th ? std::static_pointer_cast<Token>(c.th->token) : nullptr;
        case -6: return t_self && t_self->token ? std::static_pointer_cast<Token>(t_self->token)
                                               : process_token();  // NtCurrentThreadEffectiveToken
    }
    return ref_as<Token>(h, ObjType::Token, s);
}

struct Group {
    u8 authority;
    u8 count;
    u32 subs[15];
    u32 attributes;
    bool operator==(const Group&) const = default;
};

using Sid = std::array<u8, kSecurityMaxSidSize>;

struct Identity {
    Sid user{}, owner{}, primary_group{};
    bool operator==(const Identity&) const = default;
};

static u32 sid_size(const Sid& sid) {
    return sid[0] ? 8 + 4u * sid[1] : 0;
}

static u32 write_identity_sid(u64 at, const Sid& sid, Account account) {
    const u32 size = sid_size(sid);
    if (!size) return write_account_sid(at, account);
    std::memcpy(gp<void>(at), sid.data(), size);
    return size;
}

// What lsass put in a token it made. Records are shared by all processes, and are never changed
// or freed: equal ones are the same record.
struct Logon {
    u64 id;
    Identity identity;
    // The shared token word contains only the enabled bits. Keep the
    // assigned set and its defaults here, including after the service
    // manager removed privileges from a copy of this token.
    u64 assigned, defaults;
    win32k::svector<Group> groups;
    bool default_dacl_set;
    win32k::svector<u8> default_dacl;
};
struct Logons {
    std::atomic<u64> user{0};  // the user's logon session, once lsass has made one
    std::atomic<u32> count{1};
    Logon* all[8192] = {};
};
constexpr u32 kLogonShift = 48;
Logons& logons() { return win32k::shared_state<Logons>(win32k::SLOT_LOGONS); }
u64 users_logon() {
    u64 id = win32k::session_has(win32k::SLOT_LOGONS) ? logons().user.load() : 0;
    return id ? id : 0x2D3A1;
}
const Logon* logon_of(const Token& t) {
    const u32 index = t.logon;
    return index ? logons().all[index] : nullptr;
}

const Identity& identity_of(const Token& token) {
    static const Identity empty;
    const auto* record = logon_of(token);
    return record ? record->identity : empty;
}
using DefaultDacl = std::optional<std::span<const u8>>;

DefaultDacl default_dacl_of(const Token& t) {
    const auto* record = logon_of(t);
    if (!record || !record->default_dacl_set) return std::nullopt;
    return std::span<const u8>(record->default_dacl);
}

u32 add_logon(u64 id, const Identity& identity, const std::vector<Group>& g, u64 assigned, u64 defaults, DefaultDacl default_dacl) {
    ke::Guard lk;
    Logons& l = logons();
    u32 n = l.count;
    const auto acl = default_dacl.value_or(std::span<const u8>{});
    for (u32 i = 1; i < n; ++i) {
        const auto& record = *l.all[i];
        if (record.id == id && record.identity == identity && record.assigned == assigned && record.defaults == defaults &&
            record.default_dacl_set == default_dacl.has_value() &&
            std::equal(g.begin(), g.end(), record.groups.begin(), record.groups.end()) &&
            std::equal(acl.begin(), acl.end(), record.default_dacl.begin(), record.default_dacl.end())) return i;
    }
    if (n == std::size(l.all)) return 0;
    auto* r = win32k::shm_new<Logon>();
    r->id = id;
    r->identity = identity;
    r->assigned = assigned;
    r->defaults = defaults;
    r->groups.assign(g.begin(), g.end());
    r->default_dacl_set = default_dacl.has_value();
    if (!acl.empty()) r->default_dacl.assign(acl.begin(), acl.end());
    l.all[n] = r;
    l.count = n + 1;
    return n;
}

// The groups of an account, most of all Administrators; the logon session's own comes last.
std::vector<Group> account_groups(Account a) {
    if (a == Account::Anonymous) return {};  // not even Everyone
    constexpr u32 on = 7;  // MANDATORY | ENABLED_BY_DEFAULT | ENABLED
    std::vector<Group> g = {{1, 1, {0}, on}, {5, 1, {11}, on}, {5, 2, {32, 545}, on}};
    if (a == Account::User || a == Account::System) g.push_back({5, 2, {32, 544}, on | 8});
    // Services that Windows runs as NetworkService or LocalService have this account here (registry.cpp), and still make
    // objects that belong to theirs.
    if (a == Account::System) g.push_back({5, 1, {20}, on | 8}), g.push_back({5, 1, {19}, on | 8});
    if (a == Account::User) g.push_back({5, 1, {4}, on});
    g.push_back({2, 1, {0}, on});       // LOCAL
    g.push_back({5, 3, {5, 0, static_cast<u32>(logon_id(a))}, on | 0xC0000000});
    return g;
}

bool is_admins(const Group& g) { return g.authority == 5 && g.count == 2 && g.subs[0] == 32 && g.subs[1] == 544; }

std::vector<Group> groups_of(const Token& t) {
    auto* l = logon_of(t);
    std::vector<Group> all = l ? std::vector<Group>(l->groups.begin(), l->groups.end()) : account_groups(t.account);
    for (auto& g : all)
        if (t.limited && is_admins(g)) g.attributes = 0x10;  // SE_GROUP_USE_FOR_DENY_ONLY
    return all;
}

// The privileges a token has, enabled or not.
u64 held(const Token& t) {
    u64 mask = kAllPrivileges;
    // SeShutdown, SeChangeNotify, SeUndock, SeIncreaseWorkingSet, SeTimeZone: what Windows leaves to users.
    if (t.limited) mask = 1ull << 19 | 1ull << 23 | 1ull << 25 | 1ull << 33 | 1ull << 34;
    if (t.bare) mask = 1ull << 23;
    if (const auto* record = logon_of(t)) mask &= record->assigned;
    return mask;
}
u32 privilege_attributes(const Token& t, u32 luid) {
    const auto* record = logon_of(t);
    const u64 defaults = record ? record->defaults : kDefaultEnabled;
    return (t.enabled >> luid & 1 ? 2u : 0u) | (defaults >> luid & 1 ? 1u : 0u);
}
u64 logon_id(const Token& t) {
    if (auto* l = logon_of(t)) return l->id;
    return logon_id(t.account);
}

// Do not mutate a record shared with unrelated tokens. Keep the original
// group attributes, even when a filtered token exposes a deny-only group.
bool remove_privileges(Token& token, u64 removed) {
    removed &= held(token);
    if (!removed) return true;
    const auto* record = logon_of(token);
    const auto groups = record ? std::vector<Group>(record->groups.begin(), record->groups.end())
                               : account_groups(token.account);
    const u64 assigned = (record ? record->assigned : kAllPrivileges) & ~removed;
    const u64 defaults = (record ? record->defaults : kDefaultEnabled) & assigned;
    const u32 index = add_logon(logon_id(token), identity_of(token), groups, assigned, defaults, default_dacl_of(token));
    if (!index) return false;
    token.logon = index;
    token.enabled &= ~removed;
    return true;
}

bool read_group(u64 sid, u32 attributes, Group& g) {
    if (!sid || *gp<u8>(sid + 1) > 15) return false;
    g = {};
    g.authority = *gp<u8>(sid + 7);
    g.count = *gp<u8>(sid + 1);
    std::memcpy(g.subs, gp<void>(sid + 8), 4u * g.count);
    g.attributes = attributes;
    return true;
}

u32 sid_of(u64 at, const Group& g) {
    gp<u8>(at)[0] = 1;
    gp<u8>(at)[1] = g.count;
    std::memset(gp<u8>(at + 2), 0, 5);
    gp<u8>(at)[7] = g.authority;
    std::memcpy(gp<u8>(at + 8), g.subs, 4u * g.count);
    return 8 + 4u * g.count;
}

}  // namespace

u32 integrity(const Token& t) {
    constexpr u32 lower[] = {0, 0x2000, 0x1000, 0};
    return t.trust ? lower[t.trust] : t.account == Account::User ? 0x3000 : 0x4000;
}
// What a program sees as the groups: the level of trust is the last of them.
std::vector<Group> shown_groups(const Token& t) {
    auto all = groups_of(t);
    all.push_back({16, 1, {integrity(t)}, 0x60});  // SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED
    return all;
}

std::shared_ptr<Token> make_token(u64 state) {
    auto t = std::make_shared<Token>();
    t->account = static_cast<Account>(state & 0xF);
    t->session = token_session(state);
    t->impersonation = state >> 4 & 1;
    t->level = state >> 5 & 3;
    t->bare = state >> 7 & 1;
    t->trust = state >> 45 & 3;
    t->limited = state >> 47 & 1;
    t->logon = static_cast<u32>(state >> kLogonShift);
    t->enabled = state >> 8 & held(*t);
    t->id = next_luid();
    return t;
}

static u64 pack_token(const Token& t) {
    return static_cast<u64>(t.account) | u64(t.impersonation) << 4 | u64(t.level & 3) << 5 | u64(t.bare) << 7 | t.enabled << 8 |
           u64(t.trust & 3) << 45 | u64(t.limited) << 47 |
           u64(t.logon) << kLogonShift | (t.session == 0 ? kSessionZero : 0);
}

u64 token_state(Object* o) {
    auto* t = static_cast<Token*>(o);
    if (auto* shared = t->shared_state.load(std::memory_order_acquire))
        return shared->load(std::memory_order_acquire);
    if (t->client_token) return pack_token(*token_view(std::static_pointer_cast<Token>(o->shared_from_this())));
    return pack_token(*t);
}

std::shared_ptr<Token> token_view(const std::shared_ptr<Token>& token) {
    if (!token) return nullptr;
    if (token->client_token) {
        auto current = make_token(token_state(token->client_token.get()));
        current->id = token->id;
        current->impersonation = true;
        current->level = token->level;
        if (token->client_effective_only) {
            current->enabled &= token->enabled.load();
            if (!retain_effective_token_rights(*current)) {
                current->account = Account::Anonymous;
                current->enabled = 0;
                current->logon = 0;
                current->trust = 3;
                current->bare = true;
                current->limited = true;
            }
        }
        return current;
    }
    const auto* shared = token->shared_state.load(std::memory_order_acquire);
    if (!shared) return token;
    auto view = make_token(shared->load(std::memory_order_acquire));
    view->id = token->id;
    return view;
}

// The kernel lock serializes changes to a token and its initial publication.
static void update_token(const Token& token, const Token& view) {
    if (auto* shared = token.shared_state.load(std::memory_order_acquire))
        shared->store(pack_token(view), std::memory_order_release);
}

u64 system_token_state(u32 session) { return 1 | 2 << 5 | 0x1FFFFFFFFCull << 8 | (session == 0 ? kSessionZero : 0); }
u64 user_token_state() { return kDefaultEnabled << 8 | 2 << 5; }

std::shared_ptr<Token> process_token() {
    std::lock_guard lk(g_mu);
    if (!g_token) g_token = make_token(user_token_state());
    return g_token;
}

void set_process_token(u64 state) {
    std::lock_guard lk(g_mu);
    g_token = make_token(state & ~0x10ull);
}

std::shared_ptr<Token> thread_effective_token() {
    if (t_self && t_self->token) return std::static_pointer_cast<Token>(t_self->token);
    return process_token();
}

std::shared_ptr<Token> effective_token() {
    return token_view(thread_effective_token());
}

bool retain_effective_token_rights(Token& token) {
    const auto* record = logon_of(token);
    auto groups = record ? std::vector<Group>(record->groups.begin(), record->groups.end()) : account_groups(token.account);
    std::erase_if(groups, [](const Group& group) {
        constexpr u32 kEnabledOrDenyOnlyOrIntegrity = 0x04 | 0x10 | 0x20;
        return !(group.attributes & kEnabledOrDenyOnlyOrIntegrity);
    });
    const u64 enabled = held(token) & token.enabled;
    const u64 defaults = (record ? record->defaults : kDefaultEnabled) & enabled;
    const u32 index = add_logon(logon_id(token), identity_of(token), groups, enabled, defaults, default_dacl_of(token));
    if (!index) return false;
    token.logon = index;
    token.enabled = enabled;
    return true;
}

u32 write_sid(u64 at, u8 auth, std::initializer_list<u32> subs) {
    gp<u8>(at)[0] = 1;
    gp<u8>(at)[1] = static_cast<u8>(subs.size());
    std::memset(gp<u8>(at + 2), 0, 5);
    gp<u8>(at)[7] = auth;
    u32 i = 0;
    for (u32 s : subs) *gp<u32>(at + 8 + 4 * i++) = s;
    return 8 + 4 * static_cast<u32>(subs.size());
}

u32 write_account_sid(u64 at, Account a) {
    switch (a) {
        case Account::System: return write_sid(at, 5, {18});
        case Account::LocalService: return write_sid(at, 5, {19});
        case Account::NetworkService: return write_sid(at, 5, {20});
        case Account::Anonymous: return write_sid(at, 5, {7});
        default: return write_sid(at, 5, {21, 1385281523, 3014575127, 2380912836, 1000});
    }
}

u32 write_token_user_sid(u64 at, const Token& token) {
    return write_identity_sid(at, identity_of(token).user, token.account);
}

// ---- opening ------------------------------------------------------------------------------

static NTSTATUS open_process_token(u64 h, u32 access, u64 out) {
    std::shared_ptr<Token> t;
    if (auto p = remote_process(h)) {
        ke::Guard guard;
        t = make_token(p->cell ? p->cell->token : system_token_state(p->session));
    } else {
        t = process_token();
    }
    put_word(out, handles().insert(t, access));
    return st::SUCCESS;
}

NTSYS(NtOpenProcessToken) { return open_process_token(c.arg(0), c.arg32(1), c.arg(2)); }
NTSYS(NtOpenProcessTokenEx) { return open_process_token(c.arg(0), c.arg32(1), c.arg(3)); }

static NTSTATUS open_thread_token(Call& c, u64 out) {
    auto th = c.arg(0) == kCurrentThread ? find_thread(c.th->tid) : std::static_pointer_cast<Thread>([&] {
        auto o = handles().get(c.arg(0));
        return o && o->type == ObjType::Thread ? o : nullptr;
    }());
    if (!th) return st::INVALID_HANDLE;
    if (!th->token) return st::NO_TOKEN;
    put_word(out, handles().insert(th->token, c.arg32(1)));
    return st::SUCCESS;
}

NTSYS(NtOpenThreadToken) { return open_thread_token(c, c.arg(3)); }
NTSYS(NtOpenThreadTokenEx) { return open_thread_token(c, c.arg(4)); }

// Whoever hides its own rights from a server has this token meanwhile. DcomLaunch does, and opens it at once.
NTSYS(NtImpersonateAnonymousToken) {
    NTSTATUS s = st::SUCCESS;
    auto th = c.arg(0) == kCurrentThread ? find_thread(c.th->tid) : ref_as<Thread>(c.arg(0), ObjType::Thread, s);
    if (!th) return nt_success(s) ? st::INVALID_HANDLE : s;
    auto t = std::make_shared<Token>();
    t->account = Account::Anonymous;
    t->session = 0;
    t->impersonation = t->bare = true;
    t->trust = 3;
    t->enabled = 1ull << 23;
    t->id = next_luid();
    impersonate_as(*th, t);
    return st::SUCCESS;
}
NTSYS(NtImpersonateThread) { return st::SUCCESS; }

// ---- questions ----------------------------------------------------------------------------

// LUID_AND_ATTRIBUTES[]
static void put_privileges(const Token& t, u64 mask, u64 at) {
    for (u32 luid = kFirstPrivilege; luid <= kLastPrivilege; ++luid) {
        if (!(mask >> luid & 1)) continue;
        gp<u32>(at)[0] = luid;
        gp<u32>(at)[1] = 0;
        gp<u32>(at)[2] = privilege_attributes(t, luid);
        at += 12;
    }
}

NTSYS(NtQueryInformationToken) {
    NTSTATUS s;
    auto t = token_view(token_of(c, c.arg(0), s));
    if (!t) return s;
    u32 cls = c.arg32(1);
    u64 buf = c.arg(2);
    u32 len = c.arg32(3);
    u32* ret = out_ptr<u32>(c.arg(4));
    auto need = [&](u32 n) {
        if (ret) *ret = n;
        return len >= n;
    };
    auto put32 = [&](u32 v) -> NTSTATUS {
        if (!need(4)) return st::BUFFER_TOO_SMALL;
        *gp<u32>(buf) = v;
        return st::SUCCESS;
    };
    auto groups = [&](const std::vector<Group>& g) -> NTSTATUS {  // TOKEN_GROUPS
        u32 n = static_cast<u32>(g.size()), total = 8 + 16 * n;
        for (auto& x : g) total += 8 + 4u * x.count;
        if (!need(total)) return st::BUFFER_TOO_SMALL;
        *gp<u32>(buf) = n;
        u64 at = buf + 8 + 16 * n;
        for (u32 i = 0; i < n; ++i) {
            *gp<u64>(buf + 8 + 16 * i) = at;
            *gp<u64>(buf + 16 + 16 * i) = g[i].attributes;
            at += sid_of(at, g[i]);
        }
        return st::SUCCESS;
    };
    switch (cls) {
        case 1:    // TokenUser: SID_AND_ATTRIBUTES then the SID
            PN_TRACE("    user of token %llx: account %d", static_cast<unsigned long long>(token_state(t.get())), static_cast<int>(t->account));
            [[fallthrough]];
        case 4:    // TokenOwner: PSID then the SID
        case 5: {  // TokenPrimaryGroup
            const auto& identity = identity_of(*t);
            const auto& requested = cls == 1 ? identity.user : cls == 4 ? identity.owner : identity.primary_group;
            const auto& which = sid_size(requested) ? requested : identity.user;
            alignas(4) u8 sid[kSecurityMaxSidSize];
            u32 n = write_identity_sid(reinterpret_cast<u64>(sid), which, t->account), hdr = cls == 1 ? 16 : 8;
            if (!need(hdr + n)) return st::BUFFER_TOO_SMALL;
            std::memset(gp<void>(buf), 0, hdr);
            *gp<u64>(buf) = buf + hdr;
            std::memcpy(gp<void>(buf + hdr), sid, n);
            return st::SUCCESS;
        }
        case 2: return groups(shown_groups(*t));  // TokenGroups
        case 28: {  // TokenLogonSid
            for (auto& g : groups_of(*t))
                if ((g.attributes & 0xC0000000) == 0xC0000000) return groups({g});
            return st::NOT_FOUND;
        }
        case 11: case 30: case 37: case 38: return groups({});   // restricted SIDs, capabilities, device groups
        case 3: {  // TokenPrivileges
            const u64 mask = held(*t);
            const u32 n = static_cast<u32>(std::popcount(mask));
            if (!need(4 + 12 * n)) return st::BUFFER_TOO_SMALL;
            *gp<u32>(buf) = n;
            put_privileges(*t, mask, buf + 4);
            return st::SUCCESS;
        }
        case 6: {  // TokenDefaultDacl
            if (auto acl = default_dacl_of(*t)) {
                const auto size = static_cast<u32>(acl->size());
                if (!need(8 + size)) return st::BUFFER_TOO_SMALL;
                if (!AddressSpace::get().writable(buf, 8 + size)) return st::ACCESS_VIOLATION;
                *gp<u64>(buf) = size ? buf + 8 : 0;
                if (size) std::memcpy(gp<void>(buf + 8), acl->data(), size);
                return st::SUCCESS;
            }
            // Tokens created by the host before logon keep their existing default.
            if (!need(8 + 8 + 20)) return st::BUFFER_TOO_SMALL;
            u64 acl = buf + 8;
            *gp<u64>(buf) = acl;
            std::memset(gp<void>(acl), 0, 28);
            *gp<u8>(acl) = 2;
            *gp<u16>(acl + 2) = 28;
            *gp<u16>(acl + 4) = 1;
            *gp<u16>(acl + 10) = 20;
            *gp<u32>(acl + 12) = 0x10000000;
            write_sid(acl + 16, 1, {0});
            return st::SUCCESS;
        }
        case 7: {  // TokenSource
            if (!need(16)) return st::BUFFER_TOO_SMALL;
            std::memcpy(gp<void>(buf), t->account == Account::User ? "User32  " : "Advapi  ", 8);
            *gp<u64>(buf + 8) = 0x3E7;
            return st::SUCCESS;
        }
        case 8: return put32(t->impersonation ? 2 : 1);  // TokenType
        case 9:                                          // TokenImpersonationLevel
            if (!t->impersonation) return st::INVALID_INFO_CLASS;
            return put32(t->level);
        case 10: {  // TokenStatistics
            if (!need(0x38)) return st::BUFFER_TOO_SMALL;
            std::memset(gp<void>(buf), 0, 0x38);
            *gp<u64>(buf) = t->id;
            // If the user could not be logged on, lsass knows of no session of theirs: for it and the other
            // services the user's credentials are then those of the system's session. The loader of the visual style needs
            // that session's always: with the user's it gives up, and Task Manager doesn't start without the style.
            static const bool service = fcntl(win32k::kLivenessFd, F_GETFD) < 0, loader = win32k::theme_loader();
            *gp<u64>(buf + 8) = service && !t->logon && t->account == Account::User && (loader || !logons().user) ? 0x3E7 : logon_id(*t);
            *gp<u64>(buf + 0x10) = 0x7FFFFFFFFFFFFFFFull;  // ExpirationTime
            *gp<u32>(buf + 0x18) = t->impersonation ? 2 : 1;
            *gp<u32>(buf + 0x1C) = t->impersonation ? t->level : 0;
            *gp<u32>(buf + 0x28) = static_cast<u32>(shown_groups(*t).size());
            *gp<u32>(buf + 0x2C) = static_cast<u32>(std::popcount(held(*t)));
            *gp<u64>(buf + 0x30) = t->id;  // ModifiedId
            return st::SUCCESS;
        }
        case 12: return put32(t->session);  // TokenSessionId
        case 13: {  // TokenGroupsAndPrivileges
            auto g = shown_groups(*t);
            const u64 mask = held(*t);
            u32 n = static_cast<u32>(g.size()), privileges = static_cast<u32>(std::popcount(mask)), sids = 16 * n;
            for (auto& x : g) sids += 8 + 4u * x.count;
            if (!need(0x38 + sids + 12 * privileges)) return st::BUFFER_TOO_SMALL;
            std::memset(gp<void>(buf), 0, 0x38);
            u64 list = buf + 0x38, at = list + 16 * n;
            gp<u32>(buf)[0] = n;
            gp<u32>(buf)[1] = sids;
            *gp<u64>(buf + 0x08) = list;
            for (u32 i = 0; i < n; ++i) {
                gp<u64>(list)[2 * i] = at;
                gp<u64>(list)[2 * i + 1] = g[i].attributes;
                at += sid_of(at, g[i]);
            }
            at = list + sids;
            gp<u32>(buf)[8] = privileges;
            gp<u32>(buf)[9] = 12 * privileges;
            *gp<u64>(buf + 0x28) = at;
            put_privileges(*t, mask, at);
            *gp<u64>(buf + 0x30) = logon_id(*t);
            return st::SUCCESS;
        }
        case 19: return 0xC000005F;  // TokenLinkedToken: STATUS_NO_SUCH_LOGON_SESSION, there is no other half
        case 15: return put32(0);  // TokenSandBoxInert
        case 17: {  // TokenOrigin
            if (!need(8)) return st::BUFFER_TOO_SMALL;
            *gp<u64>(buf) = 0x3E7;
            return st::SUCCESS;
        }
        case 18: return put32(1);  // TokenElevationType: default
        case 20: return put32(!t->limited && (t->trust == 0));  // TokenElevation
        case 21: case 23: case 24: case 26: case 29: case 40: case 42: case 47: case 48:
            // HasRestrictions, Virtualization*, UIAccess, IsAppContainer, IsRestricted, PrivateNameSpace, ...
            return put32(0);
        case 27: return put32(1);  // TokenMandatoryPolicy: no write up
        case 25: {  // TokenIntegrityLevel
            if (!need(16 + 12)) return st::BUFFER_TOO_SMALL;
            *gp<u64>(buf) = buf + 16;
            *gp<u64>(buf + 8) = 0x60;  // SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED
            write_sid(buf + 16, 16, {integrity(*t)});
            return st::SUCCESS;
        }
        case 44: {  // TokenBnoIsolation {IsolationPrefix, IsolationEnabled}: not isolated
            if (!need(16)) return st::BUFFER_TOO_SMALL;
            std::memset(gp<void>(buf), 0, 16);
            return st::SUCCESS;
        }
        case 33: case 34: case 39: {  // claims of the user and the device, security attributes: none
            if (!need(16)) return st::BUFFER_TOO_SMALL;
            std::memset(gp<void>(buf), 0, 16);
            *gp<u16>(buf) = 1;
            return st::SUCCESS;
        }
        case 31: case 41: {  // no AppContainer SID or process trust claim  // TokenAppContainerSid: none
            if (!need(8)) return st::BUFFER_TOO_SMALL;
            *gp<u64>(buf) = 0;
            return st::SUCCESS;
        }
    }
    PN_INFO("[token] NtQueryInformationToken class %u not supported", cls);
    return st::INVALID_INFO_CLASS;
}

u32 generic_rights(u32 m, const u32* gm) {
    u32 r = m & 0x0FFFFFFF;
    if (m & 0x80000000) r |= gm[0];
    if (m & 0x40000000) r |= gm[1];
    if (m & 0x20000000) r |= gm[2];
    if (m & 0x10000000) r |= gm[3];
    return r;
}

static u32 rights_given(u32 mask, const u32* gm) { return mask & 0x02000000 /*MAXIMUM_ALLOWED*/ ? gm[3] : generic_rights(mask, gm); }

u32 file_rights(u32 mask) {
    static constexpr u32 kFile[] = {0x120089, 0x120116, 0x1200A0, 0x1F01FF};
    return rights_given(mask, kFile);
}

u32 key_rights(u32 mask) {
    static constexpr u32 kKey[] = {0x20019, 0x20006, 0x20019, 0xF003F};
    return rights_given(mask, kKey) | (mask & 0x300);  // KEY_WOW64_64KEY, KEY_WOW64_32KEY
}

// ~0 is anything.
// self: whom PRINCIPAL_SELF, S-1-5-10, stands for in this descriptor.
u32 allowed_access(u64 sd, const Token& who, const u32* gm, u64 self) {
    auto mine = groups_of(who);
    alignas(4) u8 user[kSecurityMaxSidSize];
    write_token_user_sid(reinterpret_cast<u64>(user), who);
    auto is_mine = [&](u64 sid, u32 counts = 4 /*SE_GROUP_ENABLED*/) {
        if (!sid) return false;
        static constexpr u8 principal_self[12] = {1, 1, 0, 0, 0, 0, 0, 5, 10};
        if (self && !std::memcmp(gp<void>(sid), principal_self, sizeof principal_self)) sid = self;
        if (user[1] == *gp<u8>(sid + 1) && std::memcmp(user, gp<void>(sid), 8 + 4 * user[1]) == 0) return true;
        for (auto& g : mine)
            if (g.attributes & counts && g.authority == *gp<u8>(sid + 7) && g.count == *gp<u8>(sid + 1) &&
                std::memcmp(g.subs, gp<void>(sid + 8), 4u * g.count) == 0)
                return true;
        return false;
    };
    u16 control = *gp<u16>(sd + 2);
    bool relative = control & 0x8000;
    u64 owner = relative ? (*gp<u32>(sd + 4) ? sd + *gp<u32>(sd + 4) : 0) : *gp<u64>(sd + 8);
    u64 dacl = relative ? (*gp<u32>(sd + 16) ? sd + *gp<u32>(sd + 16) : 0) : *gp<u64>(sd + 0x20);
    u32 allowed = 0, denied = 0;
    if (!(control & 4) || !dacl) allowed = ~0u;  // no DACL: anyone, anything
    if (is_mine(owner)) allowed |= 0x60000;      // READ_CONTROL | WRITE_DAC
    if (allowed != ~0u) {
        u64 ace = dacl + 8;
        for (u32 n = *gp<u16>(dacl + 4); n--; ace += *gp<u16>(ace + 2)) {
            u8 type = *gp<u8>(ace), flags = *gp<u8>(ace + 1);
            if (g_verbose >= 3) {
                std::string sid = "S-1-" + std::to_string(*gp<u8>(ace + 15));
                for (u32 k = 0; type < 2 && k < *gp<u8>(ace + 9); ++k) sid += "-" + std::to_string(*gp<u32>(ace + 16 + 4 * k));
                logf("    ace type %u mask %x %s%s", type, *gp<u32>(ace + 4), sid.c_str(), is_mine(ace + 8) ? " (held)" : "");
            }
            if ((flags & 8) || !is_mine(ace + 8, type == 1 ? 0x14 : 4)) continue;  // INHERIT_ONLY_ACE
            u32 mask = generic_rights(*gp<u32>(ace + 4), gm);
            if (type == 0) allowed |= mask & ~denied;
            else if (type == 1) denied |= mask & ~allowed;
        }
    }
    return allowed;
}

// NtAccessCheck(SecurityDescriptor, Token, DesiredAccess, GenericMapping, PrivilegeSet,
//               PrivilegeSetLength, GrantedAccess, AccessStatus)
// Programs use it to ask what a token may do, and whether it is in a group (CheckTokenMembership).
static NTSTATUS access_check(Call& c, u64 sd, u64 token, u32 desired, u64 map, u64 granted, u64 status, u64 self = 0) {
    if (!sd || !map || !granted || !status) return st::ACCESS_VIOLATION;
    std::shared_ptr<Token> who;
    if (token) {
        NTSTATUS s;
        who = token_view(token_of(c, token, s));
        if (!who) return s;
    } else {
        who = effective_token();
    }
    const u32* gm = gp<u32>(map);  // GenericRead, Write, Execute, All
    u32 asked = generic_rights(desired, gm), allowed = allowed_access(sd, *who, gm, self);
    bool maximum = asked & 0x02000000;
    asked &= ~0x02000000u;
    u32 got = maximum ? (allowed == ~0u ? gm[3] | asked : allowed) : asked;
    bool ok = (asked & ~allowed) == 0 && got != 0;
    *gp<u32>(granted) = ok ? got : 0;
    *gp<u32>(status) = ok ? 0 : 0xC0000022;
    if (!ok) PN_INFO("[token] access check: asked %x, allowed %x, as account %d", asked, allowed, static_cast<int>(who->account));
    return st::SUCCESS;
}

static void no_privileges(u64 set, u64 len) {
    if (set && len && *gp<u32>(len) >= 8) std::memset(gp<void>(set), 0, 8);
}

// NtAccessCheck(SecurityDescriptor, ClientToken, DesiredAccess, GenericMapping, PrivilegeSet, Length,
//               GrantedAccess, AccessStatus)
NTSYS(NtAccessCheck) {
    no_privileges(c.arg(4), c.arg(5));
    return access_check(c, c.arg(0), c.arg(1), c.arg32(2), c.arg(3), c.arg(6), c.arg(7));
}

// NtAccessCheckByType(SecurityDescriptor, PrincipalSelfSid, ClientToken, DesiredAccess, ObjectTypeList,
//                     ListLength, GenericMapping, PrivilegeSet, Length, GrantedAccess, AccessStatus)
NTSYS(NtAccessCheckByType) {
    no_privileges(c.arg(7), c.arg(8));
    return access_check(c, c.arg(0), c.arg(2), c.arg32(3), c.arg(6), c.arg(9), c.arg(10), c.arg(1));
}

// NtAccessCheckByTypeResultList: the same, with an answer for each of the list. Rights for single objects of it are not told apart.
NTSYS(NtAccessCheckByTypeResultList) {
    no_privileges(c.arg(7), c.arg(8));
    NTSTATUS s = access_check(c, c.arg(0), c.arg(2), c.arg32(3), c.arg(6), c.arg(9), c.arg(10), c.arg(1));
    for (u32 i = 1; nt_success(s) && i < c.arg32(5); ++i) {
        gp<u32>(c.arg(9))[i] = *gp<u32>(c.arg(9));
        gp<u32>(c.arg(10))[i] = *gp<u32>(c.arg(10));
    }
    return s;
}

// The versions that also write to the security log, of which there is none.
// NtAccessCheckAndAuditAlarm(Subsystem, HandleId, ObjectTypeName, ObjectName, SecurityDescriptor, DesiredAccess,
//                            GenericMapping, ObjectCreation, GrantedAccess, AccessStatus, GenerateOnClose)
NTSYS(NtAccessCheckAndAuditAlarm) {
    if (c.arg(10)) *gp<u8>(c.arg(10)) = 0;
    return access_check(c, c.arg(4), 0, c.arg32(5), c.arg(6), c.arg(8), c.arg(9));
}

// NtAccessCheckByTypeAndAuditAlarm(Subsystem, HandleId, ObjectTypeName, ObjectName, SecurityDescriptor,
//                                  PrincipalSelfSid, DesiredAccess, AuditType, Flags, ObjectTypeList, ListLength,
//                                  GenericMapping, ObjectCreation, GrantedAccess, AccessStatus, GenerateOnClose)
NTSYS(NtAccessCheckByTypeAndAuditAlarm) {
    if (c.arg(15)) *gp<u8>(c.arg(15)) = 0;
    return access_check(c, c.arg(4), 0, c.arg32(6), c.arg(11), c.arg(13), c.arg(14), c.arg(5));
}
NTSYS(NtOpenObjectAuditAlarm) { return st::SUCCESS; }
NTSYS(NtCloseObjectAuditAlarm) { return st::SUCCESS; }
NTSYS(NtDeleteObjectAuditAlarm) { return st::SUCCESS; }
NTSYS(NtPrivilegeObjectAuditAlarm) { return st::SUCCESS; }
NTSYS(NtPrivilegedServiceAuditAlarm) { return st::SUCCESS; }

// Capture TOKEN_DEFAULT_DACL before storing the token in shared state.
static NTSTATUS copy_default_dacl(u64 info, std::vector<u8>& acl) {
    if (!info) return st::SUCCESS;
    auto& memory = AddressSpace::get();
    if (!memory.readable(info, sizeof(u64))) return st::ACCESS_VIOLATION;
    const u64 at = *gp<u64>(info);
    if (!at) return st::SUCCESS;
    if (!memory.readable(at, 8)) return st::ACCESS_VIOLATION;
    const u16 length = *gp<u16>(at + 2);
    constexpr NTSTATUS invalid_acl = 0xC0000077;
    if (length < 8) return invalid_acl;
    if (!memory.readable(at, length)) return st::ACCESS_VIOLATION;
    acl.assign(gp<u8>(at), gp<u8>(at) + length);
    u16 stored_length, entries;
    std::memcpy(&stored_length, acl.data() + 2, sizeof stored_length);
    std::memcpy(&entries, acl.data() + 4, sizeof entries);
    if (stored_length != length || acl[0] < 2 || acl[0] > 4) return invalid_acl;
    size_t pos = 8;
    for (u16 i = 0; i < entries; ++i) {
        u16 size;
        if (length - pos < 4) return invalid_acl;
        std::memcpy(&size, acl.data() + pos + 2, sizeof size);
        if (size < 4 || size % 4 || size > length - pos) return invalid_acl;
        pos += size;
    }
    return st::SUCCESS;
}

// Each TOKEN_USER, TOKEN_OWNER and TOKEN_PRIMARY_GROUP starts with a SID pointer.
static NTSTATUS capture_identity_sid(u64 info, Sid& sid) {
    auto& memory = AddressSpace::get();
    if (!info) return st::SUCCESS;
    if (!memory.readable(info, sizeof(u64))) return st::ACCESS_VIOLATION;
    const u64 value = *gp<u64>(info);
    if (!value) return st::SUCCESS;
    if (!memory.readable(value, 8)) return st::ACCESS_VIOLATION;
    const u8 count = *gp<u8>(value + 1);
    if (*gp<u8>(value) != 1 || count > 15) return st::INVALID_PARAMETER;
    const u32 size = 8 + 4u * count;
    if (!memory.readable(value, size)) return st::ACCESS_VIOLATION;
    std::memcpy(sid.data(), gp<void>(value), size);
    return st::SUCCESS;
}

// Keep the authenticated identity from LSASS separate from the coarse account class used by the session host.
static NTSTATUS create_token(Call& c, int default_dacl_arg) {
    constexpr u64 create_token_privilege = 1ull << 2;
    const auto caller = effective_token();
    if (!can_act_as(*caller) || caller->account != Account::System ||
        !(held(*caller) & caller->enabled & create_token_privilege)) return st::PRIVILEGE_NOT_HELD;
    u64 user = c.arg(6), groups = c.arg(7), privileges = c.arg(8);
    Identity identity;
    if (NTSTATUS s = capture_identity_sid(user, identity.user); !nt_success(s)) return s;
    if (!sid_size(identity.user)) return st::INVALID_PARAMETER;
    if (NTSTATUS s = capture_identity_sid(c.arg(default_dacl_arg - 2), identity.owner); !nt_success(s)) return s;
    if (NTSTATUS s = capture_identity_sid(c.arg(default_dacl_arg - 1), identity.primary_group); !nt_success(s)) return s;
    std::vector<u8> acl;
    if (NTSTATUS s = copy_default_dacl(c.arg(default_dacl_arg), acl); !nt_success(s)) return s;
    auto t = make_token(0);
    t->account = Account::User;
    u8 user_sid[32];
    u32 user_len = write_account_sid(reinterpret_cast<u64>(user_sid), Account::User);
    if (u64 none = 0; c.arg(4) && sid_size(identity.user) == user_len && !std::memcmp(identity.user.data(), user_sid, user_len))
        logons().user.compare_exchange_strong(none, *gp<u64>(c.arg(4)));
    static constexpr u8 nt_authority[] = {1, 1, 0, 0, 0, 0, 0, 5};
    if (!std::memcmp(identity.user.data(), nt_authority, sizeof nt_authority)) {
        u32 rid = 0;
        std::memcpy(&rid, identity.user.data() + 8, sizeof rid);
        if (rid == 18) t->account = Account::System;
        else if (rid == 19) t->account = Account::LocalService;
        else if (rid == 20) t->account = Account::NetworkService;
    }
    t->session = t->account == Account::User ? 1 : 0;
    std::vector<Group> list;
    if (groups)
        for (u32 i = 0; i < *gp<u32>(groups); ++i) {
            Group g;
            if (read_group(*gp<u64>(groups + 8 + 16 * i), *gp<u32>(groups + 16 + 16 * i), g)) list.push_back(g);
        }
    // A disabled privilege may still be held. An absent privilege must
    // not appear in TokenPrivileges or be enabled by a later adjustment.
    u64 assigned = 0, defaults = 0, enabled = 0;
    const u32 count = privileges ? *gp<u32>(privileges) : 0;
    for (u32 i = 0; i < count; ++i) {
        const u64 at = privileges + 4 + 12ull * i;
        const u32 luid = *gp<u32>(at), attr = *gp<u32>(at + 8);
        if (*gp<u32>(at + 4) || luid < kFirstPrivilege || luid > kLastPrivilege || (attr & 4)) continue;
        const u64 bit = 1ull << luid;
        assigned |= bit;
        if (attr & 1) defaults |= bit;
        if (attr & 2) enabled |= bit;
    }
    t->logon = add_logon(c.arg(4) ? *gp<u64>(c.arg(4)) : 0, identity, list, assigned, defaults, std::span<const u8>(acl));
    if (!t->logon) return st::INSUFFICIENT_RESOURCES;
    t->enabled = enabled;
    t->impersonation = c.arg32(3) == 2;
    t->level = 2;
    u32 access = c.arg32(1);
    put_word(c.arg(0), handles().insert(t, access & 0x02000000 ? 0xF01FF : access));
    return st::SUCCESS;
}
// NtCreateToken(TokenHandle, DesiredAccess, ObjectAttributes, TokenType, AuthenticationId, ExpirationTime, User,
//               Groups, Privileges, ...)
NTSYS(NtCreateToken) { return create_token(c, 11); }
NTSYS(NtCreateTokenEx) { return create_token(c, 15); }

// NtPrivilegeCheck(Token, PRIVILEGE_SET {Count, Control, [LUID, Attributes]}, Result)
NTSYS(NtPrivilegeCheck) {
    NTSTATUS s;
    auto t = token_view(token_of(c, c.arg(0), s));
    if (!t) return s;
    u64 set = c.arg(1);
    u32 n = *gp<u32>(set), have = 0;
    const u64 enabled = t->enabled & held(*t);
    for (u32 i = 0; i < n; ++i)
        if (u32 luid = *gp<u32>(set + 8 + 12ull * i);
            !*gp<u32>(set + 12 + 12ull * i) && luid < 64 && (enabled >> luid & 1)) {
            *gp<u32>(set + 16 + 12ull * i) |= 0x80000000;  // SE_PRIVILEGE_USED_FOR_ACCESS
            ++have;
        }
    *gp<u8>(c.arg(2)) = *gp<u32>(set + 4) & 1 ? have == n : have != 0;
    return st::SUCCESS;
}

// ---- changes ------------------------------------------------------------------------------

static std::shared_ptr<Token> token_for_change(u64 handle, u32 access, NTSTATUS& status) {
    HandleEntry entry;
    if (!handles().entry(handle, entry)) status = st::INVALID_HANDLE;
    else if (entry.obj->type != ObjType::Token) status = st::OBJECT_TYPE_MISMATCH;
    else if ((entry.access & access) != access || static_cast<Token&>(*entry.obj).client_token)
        status = st::ACCESS_DENIED;
    else return std::static_pointer_cast<Token>(entry.obj);
    return nullptr;
}

// NtAdjustPrivilegesToken(Token, DisableAll, NewState, BufferLength, PreviousState, ReturnLength)
NTSYS(NtAdjustPrivilegesToken) {
    NTSTATUS s;
    u64 in = c.arg(2), prev = c.arg(4);
    constexpr u32 kQuery = 0x8, kAdjustPrivileges = 0x20;
    auto token = token_for_change(c.arg(0), kAdjustPrivileges | (prev ? kQuery : 0), s);
    if (!token) return s;
    ke::Guard guard;
    auto t = token_view(token);
    const u64 available = held(*t), before = t->enabled & available;
    u64 now = before, removed = 0;
    bool all = true;
    if (c.flag(1)) {
        now = 0;
    } else if (in) {
        for (u32 i = 0; i < *gp<u32>(in); ++i) {
            const u64 at = in + 4 + 12ull * i;
            const u32 luid = *gp<u32>(at), attr = *gp<u32>(at + 8);
            if (*gp<u32>(at + 4) || luid < kFirstPrivilege || luid > kLastPrivilege ||
                !((available & ~removed) >> luid & 1)) {
                all = false;
                continue;
            }
            u64 bit = 1ull << luid;
            if (attr & 4) {  // SE_PRIVILEGE_REMOVED takes precedence over ENABLED.
                removed |= bit;
                now &= ~bit;
            } else {
                now = attr & 2 ? now | bit : now & ~bit;
            }
        }
    }
    // Removed privileges cannot be restored from PreviousState. A short
    // buffer must not commit even the irreversible part of the request.
    const u64 changed = (before ^ now) & ~removed;
    const u32 count = std::popcount(changed), need = 4 + 12 * count;
    if (prev && c.arg(5)) *gp<u32>(c.arg(5)) = need;
    if (prev && c.arg32(3) < need) return st::BUFFER_TOO_SMALL;
    if (prev) {
        *gp<u32>(prev) = count;
        put_privileges(*t, changed, prev + 4);
    }
    if (!remove_privileges(*t, removed)) return st::INSUFFICIENT_RESOURCES;
    t->enabled = now;
    update_token(*token, *t);
    if (token == process_token())
        if (auto* cell = process().cell) cell->token = token_state(token.get());
    return all ? st::SUCCESS : st::NOT_ALL_ASSIGNED;
}

NTSYS(NtAdjustGroupsToken) { return st::SUCCESS; }

// (TokenHandle, Attributes, NumberOfAttributes, Buffer, Length, ReturnLength): the token has no
// security attributes, so the answer is an empty TOKEN_SECURITY_ATTRIBUTES_INFORMATION.
NTSYS(NtQuerySecurityAttributesToken) {
    constexpr u32 n = 16;  // {Version, Reserved, AttributeCount, Attribute pointer}
    if (c.arg(5)) *gp<u32>(c.arg(5)) = n;
    if (c.arg32(4) < n) return st::BUFFER_TOO_SMALL;
    std::memset(gp<void>(c.arg(3)), 0, n);
    *gp<u16>(c.arg(3)) = 1;
    return st::SUCCESS;
}

// (Token, Class, Information, Length)
NTSYS(NtSetInformationToken) {
    if (c.arg32(1) == 6) {  // TokenDefaultDacl
        HandleEntry entry;
        if (!handles().entry(c.arg(0), entry)) return st::INVALID_HANDLE;
        if (entry.obj->type != ObjType::Token) return st::OBJECT_TYPE_MISMATCH;
        if (!(entry.access & 0x80u)) return st::ACCESS_DENIED;  // TOKEN_ADJUST_DEFAULT
        if (c.arg32(3) < sizeof(u64)) return st::INFO_LENGTH_MISMATCH;
        if (!c.arg(2)) return st::ACCESS_VIOLATION;
        std::vector<u8> acl;
        if (NTSTATUS s = copy_default_dacl(c.arg(2), acl); !nt_success(s)) return s;
        auto token = std::static_pointer_cast<Token>(entry.obj);
        if (token->client_token) return st::ACCESS_DENIED;
        ke::Guard guard;
        auto t = token_view(token);
        const auto* record = logon_of(*t);
        auto groups = record ? std::vector<Group>(record->groups.begin(), record->groups.end())
                             : account_groups(t->account);
        const u64 assigned = record ? record->assigned : kAllPrivileges;
        const u64 defaults = record ? record->defaults : kDefaultEnabled;
        const u32 index = add_logon(logon_id(*t), identity_of(*t), groups, assigned, defaults, std::span<const u8>(acl));
        if (!index) return st::INSUFFICIENT_RESOURCES;
        t->logon = index;
        update_token(*token, *t);
        return st::SUCCESS;
    }
    NTSTATUS s;
    const u32 cls = c.arg32(1);
    constexpr u32 kAdjustDefault = 0x80, kAdjustSession = 0x100;
    auto token = cls == 12 || cls == 25
        ? token_for_change(c.arg(0), cls == 12 ? kAdjustSession : kAdjustDefault, s)
        : token_of(c, c.arg(0), s);
    if (!token) return s;
    ke::Guard guard;
    auto t = token_view(token);
    if (cls == 12) {  // TokenSessionId: what is started with the token is in that session.
        if (c.arg32(3) != sizeof(u32)) return st::INFO_LENGTH_MISMATCH;
        if (!AddressSpace::get().readable(c.arg(2), sizeof(u32))) return st::ACCESS_VIOLATION;
        const u32 to = *gp<u32>(c.arg(2));
        if (to == t->session) return st::SUCCESS;
        const auto actor = effective_token();
        if (!can_act_as(*actor) || actor->account != Account::System) return st::PRIVILEGE_NOT_HELD;
        if (to > 1) return st::INVALID_PARAMETER;
        t->session = to;  // lsass does so with the token of who logs on
        update_token(*token, *t);
        return st::SUCCESS;
    }
    if (cls == 25) {  // TokenIntegrityLevel
        Group g;
        if (c.arg32(3) < 16 || !read_group(*gp<u64>(c.arg(2)), 0, g) || g.authority != 16 || g.count != 1) return st::INVALID_PARAMETER;
        if (g.subs[0] < integrity(*t)) {
            t->trust = g.subs[0] < 0x1000 ? 3 : g.subs[0] < 0x2000 ? 2 : g.subs[0] < 0x3000 ? 1 : t->trust;
            update_token(*token, *t);
        }
    }
    return st::SUCCESS;
}

// NtDuplicateToken(Token, Access, ObjectAttributes, EffectiveOnly, TokenType, NewToken)
NTSYS(NtDuplicateToken) {
    NTSTATUS s;
    auto t = token_of(c, c.arg(0), s);
    if (!t) return s;
    auto n = make_token(token_state(t.get()));
    n->impersonation = c.arg32(4) == 2;
    // The level comes with OBJECT_ATTRIBUTES.SecurityQualityOfService.
    if (u64 qos = c.arg(2) ? *gp<u64>(c.arg(2) + 0x28) : 0) n->level = *gp<u32>(qos + 4) & 3;
    put_word(c.arg(5), handles().insert(n, c.arg32(1), handle_attributes(c.arg(2))));
    return st::SUCCESS;
}

// NtFilterToken(Existing, Flags, SidsToDisable, PrivilegesToDelete, RestrictedSids, NewToken)
NTSYS(NtFilterToken) {
    NTSTATUS s;
    auto t = token_of(c, c.arg(0), s);
    if (!t) return s;
    auto n = make_token(token_state(t.get()));
    const u32 flags = c.arg32(1);
    if (u64 off = c.arg(2))  // TOKEN_GROUPS. Of the groups only Administrators makes a difference here.
        for (u32 i = 0; i < *gp<u32>(off); ++i) {
            Group g;
            if (read_group(*gp<u64>(off + 8 + 16 * i), 0, g) && is_admins(g)) n->limited = true;
        }
    if (flags & 1) n->bare = true;  // DISABLE_MAX_PRIVILEGE ignores PrivilegesToDelete.
    else if (const u64 list = c.arg(3)) {
        u64 removed = 0;
        const u32 count = *gp<u32>(list);
        for (u32 i = 0; i < count; ++i) {
            const u64 at = list + 4 + 12ull * i;
            const u32 luid = *gp<u32>(at);
            if (!*gp<u32>(at + 4) && luid >= kFirstPrivilege && luid <= kLastPrivilege) removed |= 1ull << luid;
        }
        if (!remove_privileges(*n, removed)) return st::INSUFFICIENT_RESOURCES;
    }
    if (flags & 4) {                // LUA_TOKEN: what a program gets that did not ask for an administrator
        n->limited = true;
        if (!n->trust) n->trust = 1;
    }
    n->enabled &= held(*n);
    put_word(c.arg(5), handles().insert(n, 0xF01FF));
    return st::SUCCESS;
}

// NtCreateLowBoxToken(NewToken, Existing, Access, ObjectAttributes, PackageSid, CapabilityCount, Capabilities, HandleCount, Handles).
// A token for a process in an AppContainer. Nothing here keeps such a process apart: it is the existing token once more, and says so
// when it is asked (TokenIsAppContainer).
NTSYS(NtCreateLowBoxToken) {
    NTSTATUS s;
    auto t = token_of(c, c.arg(1), s);
    if (!t) return s;
    put_word(c.arg(0), handles().insert(make_token(token_state(t.get())), c.arg32(2), handle_attributes(c.arg(3))));
    return st::SUCCESS;
}

NTSYS(NtCompareTokens) {
    NTSTATUS s;
    auto a = token_view(token_of(c, c.arg(0), s));
    if (!a) return s;
    auto b = token_view(token_of(c, c.arg(1), s));
    if (!b) return s;
    *gp<u8>(c.arg(2)) = a->account == b->account && a->logon == b->logon && a->limited == b->limited && a->bare == b->bare;
    return st::SUCCESS;
}

NTSYS(NtAllocateLocallyUniqueId) {
    *gp<u64>(c.arg(0)) = next_luid();
    return st::SUCCESS;
}

}  // namespace pn
