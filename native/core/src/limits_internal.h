/* SPDX-License-Identifier: MIT
 * Kiln-internal (NOT core/abi, NOT kiln-abi, NOT the SDK): checked with the build stamp, never an ABI promise.
 *
 * kiln.internal.limits v1: private core accounting, sizing and snapshot transaction service for Kiln's own limit
 * owners (vfx, playeranim, characters, build, worldtables, content, world, assets, ui, markers, quests, abilities).
 *  - Resolved only through the services' KilnApi (the core's kiln.internal. name rule, api.cpp). Plugins, native mods,
 *    and the managed host never see it, and nobody may publish the name.
 *  - All cross-DLL inputs are copied values, lengths and KilnOwner ids; no function pointers into a service DLL are
 *    retained, and core never holds its mutex across allocation, engine callbacks or report I/O.
 *  - One transaction belongs to one owner and reset generation. Prerequisites are acquired in stable key order and
 *    released in reverse on cancel, error or owner revocation.
 *  - Read-only public room queries go through kiln.limits v1 (abi/services/kiln_limits.h).
 */
#pragma once
#include <cstddef>
#include <cstdint>

#include "kiln_api.h"
#include "services/kiln_capacity.h"

#define KILN_LIMITS_INTERNAL_SERVICE "kiln.internal.limits"
#define KILN_LIMITS_INTERNAL_VERSION 1u

#define KILN_LIMIT_KEY_MAX 96u
#define KILN_LIMIT_REASON_MAX 256u
#define KILN_LIMIT_KEEP_PREPARED UINT64_MAX

extern "C" {

/* Applicable side bitmask */
enum {
    KILN_LIMIT_SIDE_SERVER = 1u,
    KILN_LIMIT_SIDE_CLIENT = 2u,
    KILN_LIMIT_SIDE_BOTH = 3u,
};

/* Limit scope */
enum {
    KILN_LIMIT_SCOPE_PROCESS = 0u,
    KILN_LIMIT_SCOPE_WORLD = 1u,
    KILN_LIMIT_SCOPE_INSTANCE = 2u, /* per renderer, open menu, or transient list */
};

/* Reset point / lifetime boundary */
enum {
    KILN_LIMIT_RESET_PROCESS = 0u,
    KILN_LIMIT_RESET_RENDERER = 1u,
    KILN_LIMIT_RESET_WORLD = 2u,
    KILN_LIMIT_RESET_MENU = 3u,
    KILN_LIMIT_RESET_FRAME = 4u,
    KILN_LIMIT_RESET_SAVE = 5u,
    KILN_LIMIT_RESET_MESSAGE = 6u,
};

/* Fixed documented units */
enum {
    KILN_LIMIT_UNIT_INVALID = 0u,
    KILN_LIMIT_UNIT_ENTRIES = 1u,
    KILN_LIMIT_UNIT_BYTES = 2u,
    KILN_LIMIT_UNIT_COLOURS = 3u,
    KILN_LIMIT_UNIT_ROWS = 4u,
    KILN_LIMIT_UNIT_MESHES = 5u,
    KILN_LIMIT_UNIT_CURVES = 6u,
    KILN_LIMIT_UNIT_SOUNDS = 7u,
    KILN_LIMIT_UNIT_RECIPES = 8u,
    KILN_LIMIT_UNIT_WORKSHOPS = 9u,
    KILN_LIMIT_UNIT_PROGRAMS = 10u,
    KILN_LIMIT_UNIT_CALLBACKS = 11u,
    KILN_LIMIT_UNIT_SHAPES = 12u,
    KILN_LIMIT_UNIT_HASHES = 13u,
    KILN_LIMIT_UNIT_LISTS = 14u,
    KILN_LIMIT_UNIT_MATERIALS = 15u,
    KILN_LIMIT_UNIT_MODELS = 16u,
    KILN_LIMIT_UNIT_DECALS = 17u,
    KILN_LIMIT_UNIT_CLUSTERS = 18u,
    KILN_LIMIT_UNIT_TEXTURES = 19u,
    KILN_LIMIT_UNIT_QUEUES = 20u,
    KILN_LIMIT_UNIT_TILES = 21u,
    KILN_LIMIT_UNIT_MARKERS = 22u,
    KILN_LIMIT_UNIT_WIDGETS = 23u,
    KILN_LIMIT_UNIT_TABS = 24u,
    KILN_LIMIT_UNIT_STEPS = 25u,
    KILN_LIMIT_UNIT_AREAS = 26u,
    KILN_LIMIT_UNIT_ITEMS = 27u,
    KILN_LIMIT_UNIT_STATES = 28u,
    KILN_LIMIT_UNIT_TRIGGERS = 29u,
    KILN_LIMIT_UNIT_STORES = 30u,
    KILN_LIMIT_UNIT_BODIES = 31u,
    KILN_LIMIT_UNIT_MESSAGES = 32u,
    KILN_LIMIT_UNIT_RECORDS = 33u,
    KILN_LIMIT_UNIT_SLOTS = 34u,
    KILN_LIMIT_UNIT_BITS = 35u,
    KILN_LIMIT_UNIT_CHUNKS = 36u,
    KILN_LIMIT_UNIT_PAGES = 37u,
    KILN_LIMIT_UNIT_BOXES = 38u,
    KILN_LIMIT_UNIT_JOBS = 39u,
    KILN_LIMIT_UNIT_LINES = 40u,
    KILN_LIMIT_UNIT_TIMERS = 41u,
    KILN_LIMIT_UNIT_DEVICES = 42u,
    KILN_LIMIT_UNIT_STRINGS = 43u,
    KILN_LIMIT_UNIT_EVENTS = 44u,
    KILN_LIMIT_UNIT_QUERIES = 45u,
    KILN_LIMIT_UNIT_LINKS = 46u,
    KILN_LIMIT_UNIT_TARGETS = 47u,
    KILN_LIMIT_UNIT_VERTICES = 48u,
    KILN_LIMIT_UNIT_LAYERS = 49u,
    KILN_LIMIT_UNIT_PACKS = 50u,
    KILN_LIMIT_UNIT_MILLISECONDS = 51u,
    KILN_LIMIT_UNIT_BUCKETS = 52u,
    KILN_LIMIT_UNIT_COUNT = 53u,
};

/* Limit class bitmask (A..E from LIMITS.md) */
enum {
    KILN_LIMIT_CLASS_A = 1u << 0, /* creation size */
    KILN_LIMIT_CLASS_B = 1u << 1, /* growth */
    KILN_LIMIT_CLASS_C = 1u << 2, /* fixed storage */
    KILN_LIMIT_CLASS_D = 1u << 3, /* encoded width / index / bitset */
    KILN_LIMIT_CLASS_E = 1u << 4, /* agreed network or save format (never growable silently) */
};

/* Extension binding mechanism (D and E never select a fourth patcher) */
enum {
    KILN_LIMIT_BIND_NONE = 0u,
    KILN_LIMIT_BIND_SIZE_AT_CREATION = 1u,
    KILN_LIMIT_BIND_GROW_OWNED_STORAGE = 2u,
    KILN_LIMIT_BIND_REPLACE_FIXED_LAYOUT = 3u,
};

/* Register decision */
enum {
    KILN_LIMIT_DECISION_EXTEND_1 = 0u,
    KILN_LIMIT_DECISION_EXTEND_2 = 1u,
    KILN_LIMIT_DECISION_EXTEND_3 = 2u,
    KILN_LIMIT_DECISION_EXTEND_4 = 3u,
    KILN_LIMIT_DECISION_ALREADY_GOOD = 4u,
    KILN_LIMIT_DECISION_NAME_ONLY = 5u,
    KILN_LIMIT_DECISION_CANNOT_EXTEND = 6u,
};

/* Descriptor policy flags */
enum {
    KILN_LIMIT_DESC_FAMILY = 1u << 0,            /* parameterized prefix key (e.g. recipes.workshop.*) */
    KILN_LIMIT_DESC_ACTIVE_WRITER = 1u << 1,     /* extension active in this release (writers of the finished batches only) */
    KILN_LIMIT_DESC_UNSAMPLED = 1u << 2,         /* unsampled until observed */
    KILN_LIMIT_DESC_BYTE_HEAP = 1u << 3,         /* large device/process byte heap: +1/8 on added bytes, never double */
    KILN_LIMIT_DESC_POW2 = 1u << 4,              /* round capacity / request up to power of two */
    KILN_LIMIT_DESC_LEAVE_ONE_EMPTY = 1u << 5,   /* open-addressing map leaving one empty bucket */
    KILN_LIMIT_DESC_EXCLUDES_NULL_SLOT = 1u << 6,/* slot 0 reserved/unavailable; excluded from admissible capacity */
    KILN_LIMIT_DESC_PEAK_ONLY = 1u << 7,         /* transient list/heap: report peak/last build, generic room NotReady */
    KILN_LIMIT_DESC_DOUBLE_ON_GROW = 1u << 8,    /* relocatable map/vector: grow to at least 2x previous on miss */
};

/* KilnLimitContribution.flags */
enum {
    KILN_LIMIT_CONTRIB_MOD = 0u,       /* admitted Kiln/mod contribution */
    KILN_LIMIT_CONTRIB_GAME = 1u,      /* game contribution */
    KILN_LIMIT_CONTRIB_CANDIDATE = 2u, /* newly requested addition judged by this prepare() */
    KILN_LIMIT_CONTRIB_EXTERNAL = 4u,  /* external / non-Kiln loader contribution */
    KILN_LIMIT_CONTRIB_CLAIMANT = 8u,  /* secondary/overridden claimant recorded for diagnosis only */
};

/* KilnLimitPrepareRequest.flags */
enum {
    KILN_LIMIT_PREPARE_NONE = 0u,
    KILN_LIMIT_PREPARE_GROW_DOUBLE = 1u << 0,      /* force >= 2x current capacity on miss */
    KILN_LIMIT_PREPARE_BYTE_HEAP = 1u << 1,        /* apply +1/8 to added bytes only, no auto-double */
    KILN_LIMIT_PREPARE_KEEP_EXISTING = 1u << 2,    /* live table: keep current_capacity if demand fits */
    KILN_LIMIT_PREPARE_NO_EXTEND = 1u << 3,        /* unqualified/foreign build: do not raise above base */
    KILN_LIMIT_PREPARE_EXTERNAL_UNKNOWN = 1u << 4, /* unknown external usage: supply no positive room */
    KILN_LIMIT_PREPARE_PEAK_OBSERVATION = 1u << 5, /* transient list/heap: record peak/last build */
    KILN_LIMIT_PREPARE_OVERRIDE_RESERVE = 1u << 6, /* use req.reserved literally instead of max(req.reserved, desc.reserve) */
};

/* KilnLimitCommit.flags */
enum {
    KILN_LIMIT_COMMIT_NONE = 0u,
    KILN_LIMIT_COMMIT_EXPANDED = 1u << 0, /* capacity is genuinely raised beyond stock_capacity */
    KILN_LIMIT_COMMIT_PEAK = 1u << 1,     /* transient peak / last-build observation */
};

/* KilnLimitObserve.flags */
enum {
    KILN_LIMIT_OBSERVE_NONE = 0u,
    KILN_LIMIT_OBSERVE_EXPANDED = 1u << 0,
    KILN_LIMIT_OBSERVE_UNKNOWN_USAGE = 1u << 1,
    KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN = 1u << 2,
    KILN_LIMIT_OBSERVE_PEAK_ONLY = 1u << 3,
    KILN_LIMIT_OBSERVE_REFUSAL = 1u << 4,
    KILN_LIMIT_OBSERVE_KEEP_COUNTS = 1u << 5,
};

/* Refusal / failure codes */
enum {
    KILN_LIMIT_REFUSAL_NONE = 0u,
    KILN_LIMIT_REFUSAL_INVALID_KEY = 1u,
    KILN_LIMIT_REFUSAL_WRONG_OWNER = 2u,
    KILN_LIMIT_REFUSAL_OWNER_REVOKED = 3u,
    KILN_LIMIT_REFUSAL_STALE_GENERATION = 4u,
    KILN_LIMIT_REFUSAL_INSTANCE_ENDED = 5u,
    KILN_LIMIT_REFUSAL_NOT_EXTENDABLE = 6u,
    KILN_LIMIT_REFUSAL_EXCEEDS_MAX = 7u,
    KILN_LIMIT_REFUSAL_OVERFLOW = 8u,
    KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED = 9u,
    KILN_LIMIT_REFUSAL_EXTERNAL_UNKNOWN = 10u,
    KILN_LIMIT_REFUSAL_BUSY = 11u,
    KILN_LIMIT_REFUSAL_BACKING_FAILED = 12u,
    KILN_LIMIT_REFUSAL_UNQUALIFIED = 13u,
};

typedef struct KilnLimitScope {
    uint32_t scope_kind;  /* KILN_LIMIT_SCOPE_PROCESS / WORLD / INSTANCE */
    uint32_t world_kind;  /* KILN_WORLD_SERVER (0), KILN_WORLD_CLIENT (2), or KILN_CAPACITY_NO_WORLD_KIND */
    uint32_t generation;  /* monotonic generation per reset boundary (world generation, renderer/rebuild gen; 0 allowed for process) */
    uint32_t instance_id; /* 0 for singleton; 1, 2, ... for concurrent instances (second renderer, concurrent menu) */
} KilnLimitScope;

typedef struct KilnLimitContribution {
    KilnStr contributor; /* mod id or source label (copied & sanitized by core) */
    uint64_t quantity;   /* demand in the limit's fixed unit */
    uint32_t flags;      /* KILN_LIMIT_CONTRIB_* */
    uint32_t reserved0;
} KilnLimitContribution;

typedef struct KilnLimitDependency {
    KilnStr key;                /* prerequisite limit key */
    KilnLimitScope scope;       /* scope of prerequisite */
    uint64_t needed_additional; /* additional units to reserve from prerequisite while transaction is in flight */
} KilnLimitDependency;

typedef struct KilnLimitDescriptor {
    uint32_t size;              /* set by caller: sizeof(KilnLimitDescriptor) */
    uint32_t index;             /* stable 0-based catalogue index */
    uint32_t flags;             /* KILN_LIMIT_DESC_* */
    uint32_t side_mask;         /* KILN_LIMIT_SIDE_* */
    uint32_t scope_kind;        /* KILN_LIMIT_SCOPE_* */
    uint32_t reset_point;       /* KILN_LIMIT_RESET_* */
    uint32_t unit;              /* KILN_LIMIT_UNIT_* */
    uint32_t class_mask;        /* KILN_LIMIT_CLASS_* bitmask */
    uint32_t binding;           /* KILN_LIMIT_BIND_* */
    uint32_t decision;          /* KILN_LIMIT_DECISION_* */
    uint32_t element_size;      /* element layout size in bytes (0 if variable or N/A) */
    uint32_t register_row;      /* 1..248 from LIMITS.md */
    uint32_t load_num;          /* hash load numerator (0 if not a hash map) */
    uint32_t load_den;          /* hash load denominator (0 if not a hash map) */
    uint64_t stock_default;     /* documented stock value (0 if variable/unknown); owners pass measured live stock */
    uint64_t reserve;           /* default protected reservation */
    uint64_t quantum;           /* rounding quantum (0/1 = exact) */
    uint64_t max_representable; /* hard architectural bound (UINT64_MAX if none) */
    KilnStr canonical_key;      /* static string in core */
    KilnStr display_name;       /* static string in core */
    KilnStr owner_name;         /* static string in core */
    KilnStr unit_name;          /* static string in core */
    KilnStr site_group;         /* static string in core */
    KilnStr stock_source;       /* static string in core */
    KilnStr prerequisite_key;   /* static string in core (empty if none) */
    KilnStr sibling_bound_key;  /* static string in core (empty if none) */
    KilnStr refusal_unit;       /* static string in core */
} KilnLimitDescriptor;

typedef struct KilnLimitPrepareRequest {
    uint32_t size;              /* set by caller: sizeof(KilnLimitPrepareRequest) */
    uint32_t flags;             /* KILN_LIMIT_PREPARE_* */
    KilnOwner owner;            /* calling service owner (non-zero, alive) */
    KilnStr key;                /* exact key or family instance (e.g. "recipes.workshop.42") */
    KilnLimitScope scope;
    uint64_t stock_capacity;    /* unmodified game's measured capacity on this build */
    uint64_t current_capacity;  /* current live capacity (0 = stock_capacity) */
    uint64_t floor_capacity;    /* existing Kiln floor (0 = stock_capacity) */
    uint64_t max_capacity;      /* caller device/type cap (0 = catalogue max_representable) */
    uint64_t game_used;         /* measured clean game occupancy */
    uint64_t kiln_used;         /* measured active Kiln/mod occupancy before requested_add */
    uint64_t reserved;          /* protected reservation (combined with catalogue reserve unless OVERRIDE_RESERVE) */
    uint64_t requested_add;     /* candidate new addition being evaluated */
    const KilnLimitContribution* contributions;
    size_t contribution_count;
    const KilnLimitDependency* dependencies;
    size_t dependency_count;
    KilnStr phase;              /* optional observation phase label ("boot", "refill", "rebuild", ...) */
    KilnStr reason_hint;        /* optional caller explanation when NO_EXTEND / unqualified */
} KilnLimitPrepareRequest;

typedef struct KilnLimitPrepareReply {
    uint32_t size;              /* set by caller: sizeof(KilnLimitPrepareReply) */
    uint32_t admitted;          /* 1 = admitted (ticket issued), 0 = refused */
    uint32_t refusal_code;      /* KILN_LIMIT_REFUSAL_* (0 if admitted) */
    uint32_t needs_extension;   /* 1 if proposed_capacity > baseline capacity */
    uint64_t ticket;            /* opaque ticket handle (non-zero iff admitted == 1) */
    uint64_t expected_revision; /* entry revision captured by the ticket */
    uint64_t proposed_capacity; /* checked admissible capacity (or bytes) */
    uint64_t proposed_buckets;  /* physical hash buckets when hash map rule applies, else 0 */
    uint64_t total_demand;      /* checked U + R */
    uint64_t headroom;          /* proposed_capacity - total_demand when admitted */
    char reason[KILN_LIMIT_REASON_MAX]; /* NUL-terminated refusal or decision note */
} KilnLimitPrepareReply;

typedef struct KilnLimitCommit {
    uint32_t size;             /* set by caller: sizeof(KilnLimitCommit) */
    uint32_t flags;            /* KILN_LIMIT_COMMIT_* */
    KilnOwner owner;           /* must match ticket owner */
    uint64_t ticket;           /* ticket from prepare() */
    uint64_t actual_capacity;  /* actual installed/observed capacity (must cover demand) */
    uint64_t actual_game_used; /* KILN_LIMIT_KEEP_PREPARED to keep prepared game_used */
    uint64_t actual_kiln_used; /* KILN_LIMIT_KEEP_PREPARED to keep prepared kiln_used + requested_add */
    uint64_t actual_reserved;  /* KILN_LIMIT_KEEP_PREPARED to keep prepared reserved */
    uint64_t peak_used;        /* optional peak / last-build usage for transient heaps/lists */
    KilnStr phase;             /* optional phase label override */
} KilnLimitCommit;

typedef struct KilnLimitObserve {
    uint32_t size;              /* set by caller: sizeof(KilnLimitObserve) */
    uint32_t flags;             /* KILN_LIMIT_OBSERVE_* */
    KilnOwner owner;            /* calling service owner (non-zero, alive) */
    KilnStr key;                /* exact key or family instance */
    KilnLimitScope scope;
    uint32_t readiness;         /* KILN_CAPACITY_* */
    uint32_t refusal_code;      /* optional KILN_LIMIT_REFUSAL_* when OBSERVE_REFUSAL is set */
    uint64_t stock_capacity;
    uint64_t effective_capacity;
    uint64_t game_used;
    uint64_t kiln_used;
    uint64_t reserved;
    uint64_t peak_used;
    uint64_t requested_add;
    const KilnLimitContribution* contributions;
    size_t contribution_count;
    KilnStr phase;
    KilnStr reason;
} KilnLimitObserve;

typedef struct KilnLimitsInternalApi {
    KilnServiceHeader header; /* { sizeof(KilnLimitsInternalApi), KILN_LIMITS_INTERNAL_VERSION } */
    KilnResult(KILN_CALL* lookup)(KilnStr key, KilnLimitDescriptor* out);
    KilnResult(KILN_CALL* prepare)(const KilnLimitPrepareRequest* req, KilnLimitPrepareReply* out);
    KilnResult(KILN_CALL* commit)(const KilnLimitCommit* req, uint64_t* out_revision);
    KilnResult(KILN_CALL* cancel)(KilnOwner owner, uint64_t ticket, uint32_t refusal_code, KilnStr reason);
    KilnResult(KILN_CALL* observe)(const KilnLimitObserve* req, uint64_t* out_revision);
    KilnResult(KILN_CALL* end)(KilnOwner owner, KilnStr key, const KilnLimitScope* scope);
} KilnLimitsInternalApi;

}  // extern "C"

static_assert(sizeof(KilnLimitScope) == 16 && offsetof(KilnLimitScope, instance_id) == 12, "KilnLimitScope layout");
static_assert(sizeof(KilnLimitContribution) == 32 && offsetof(KilnLimitContribution, quantity) == 16,
              "KilnLimitContribution layout");
static_assert(sizeof(KilnLimitDependency) == 40 && offsetof(KilnLimitDependency, needed_additional) == 32,
              "KilnLimitDependency layout");
static_assert(sizeof(KilnLimitDescriptor) == 232 && offsetof(KilnLimitDescriptor, canonical_key) == 88 &&
                  offsetof(KilnLimitDescriptor, refusal_unit) == 216,
              "KilnLimitDescriptor layout");
static_assert(sizeof(KilnLimitPrepareRequest) == 176 && offsetof(KilnLimitPrepareRequest, contributions) == 112 &&
                  offsetof(KilnLimitPrepareRequest, reason_hint) == 160,
              "KilnLimitPrepareRequest layout");
static_assert(sizeof(KilnLimitPrepareReply) == 320 && offsetof(KilnLimitPrepareReply, ticket) == 16 &&
                  offsetof(KilnLimitPrepareReply, reason) == 64,
              "KilnLimitPrepareReply layout");
static_assert(sizeof(KilnLimitCommit) == 80 && offsetof(KilnLimitCommit, actual_capacity) == 24 &&
                  offsetof(KilnLimitCommit, phase) == 64,
              "KilnLimitCommit layout");
static_assert(sizeof(KilnLimitObserve) == 160 && offsetof(KilnLimitObserve, stock_capacity) == 56 &&
                  offsetof(KilnLimitObserve, reason) == 144,
              "KilnLimitObserve layout");
static_assert(sizeof(KilnLimitsInternalApi) == 56 && offsetof(KilnLimitsInternalApi, lookup) == 8 &&
                  offsetof(KilnLimitsInternalApi, prepare) == 16 && offsetof(KilnLimitsInternalApi, commit) == 24 &&
                  offsetof(KilnLimitsInternalApi, cancel) == 32 && offsetof(KilnLimitsInternalApi, observe) == 40 &&
                  offsetof(KilnLimitsInternalApi, end) == 48,
              "kiln.internal.limits v1 (Kiln-internal; checked with the build stamp, not an ABI promise)");
