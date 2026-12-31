// SPDX-License-Identifier: MIT
// Client-side last-drawn look cache (kiln/data/looks/drawn.json; since 0.2.0-dev.33.45).
// Records what this client actually drew for its local player while in a world (body parts, placed parts, hidden regions,
// shape/proportions, body tints, hair/beard gradient) keyed only by character GUID (never player name). Covers cases where
// the client sidecar kiln/data/characters/<id>.json is absent or older (ServerCharacters.Enabled, importProgress: false,
// or crash before save). Writes run off the game's threads, at most once per change, and any broken file is ignored quietly.
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Kiln;

/// <summary>Extra drawn body colours from <see cref="Visuals"/> (skin/eyebrow/eye ABGR tints, hair/beard gradient preset).</summary>
internal readonly record struct DrawnBodyColors(
    uint? SkinAbgr,
    uint? EyeBrowAbgr,
    uint? EyeAbgr,
    uint HairColorId,
    uint BeardColorId)
{
    internal static readonly DrawnBodyColors None = default;
    internal bool IsEmpty => SkinAbgr is null && EyeBrowAbgr is null && EyeAbgr is null && HairColorId == 0 && BeardColorId == 0;
}

internal static class DrawnLookCache
{
    private const int FormatVersion = 1;
    private const int MaxEntries = 64;
    // Wait until a world session has received initial server snapshots before ever overwriting a cached look with vanilla.
    private const int SettleTicksForEmpty = 45;

    internal sealed class CacheFile
    {
        [JsonPropertyName("format")] public int Format { get; set; } = FormatVersion;
        [JsonPropertyName("entries")] public Dictionary<string, CacheEntry>? Entries { get; set; }
    }

    internal sealed class CacheEntry
    {
        [JsonPropertyName("updatedUnixMs")] public long UpdatedUnixMs { get; set; }
        [JsonPropertyName("look")] [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public LookOverlayValue? Look { get; set; }
        [JsonPropertyName("skinAbgr")] [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public uint? SkinAbgr { get; set; }
        [JsonPropertyName("eyeBrowAbgr")] [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public uint? EyeBrowAbgr { get; set; }
        [JsonPropertyName("eyeAbgr")] [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public uint? EyeAbgr { get; set; }

        [JsonPropertyName("hideHair")] [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool HideHair { get; set; }
        [JsonPropertyName("hideBeard")] [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool HideBeard { get; set; }

        internal bool IsEmpty => !HideHair && !HideBeard && (Look is null || Look.IsEmpty) && SkinAbgr is null && EyeBrowAbgr is null && EyeAbgr is null;

        internal bool SameContent(CacheEntry? other) => other is not null &&
            SkinAbgr == other.SkinAbgr && EyeBrowAbgr == other.EyeBrowAbgr && EyeAbgr == other.EyeAbgr &&
            HideHair == other.HideHair && HideBeard == other.HideBeard && SavedLooks.Same(Look, other.Look);

        internal CacheEntry Copy() => new()
        {
            UpdatedUnixMs = UpdatedUnixMs,
            Look = Look?.Copy(),
            HideHair = HideHair,
            HideBeard = HideBeard,
            SkinAbgr = SkinAbgr,
            EyeBrowAbgr = EyeBrowAbgr,
            EyeAbgr = EyeAbgr,
        };
    }

    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        IncludeFields = true,
        WriteIndented = false,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
    };

    private static readonly object Gate = new();
    private static readonly object FileGate = new();
    private static Dictionary<string, CacheEntry> _entries = new(StringComparer.OrdinalIgnoreCase);
    private static bool _loaded;
    private static int _dirty = 1;
    private static CacheFile? _pending;
    private static string? _pendingPath;
    private static bool _writerRunning;
    private static Task? _writerTask;
    private static uint _worldSession;
    private static int _worldTicks;
    private static long _worldStartMs;
    private static long _writeCount;

    // Test seams
    internal static string? PathOverride;
    internal static Func<Guid, (LookOverlayValue? Overlay, long UpdatedUnixMs)>? SidecarReaderOverride;
    internal static Func<long>? NowUnixMsOverride;
    internal static long WriteCount => Interlocked.Read(ref _writeCount);

    private static string FilePath => PathOverride ?? Path.Combine(KilnPaths.Root, "data", "looks", "drawn.json");
    private static long NowUnixMs() => NowUnixMsOverride?.Invoke() ?? DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();

    internal static void NotifyChanged() => Volatile.Write(ref _dirty, 1);

    internal static void OnLeftWorld()
    {
        lock (Gate)
        {
            _worldSession = 0;
            _worldTicks = 0;
            _worldStartMs = 0;
        }
    }

    /// <summary>Called on client tick while in a world; captures the local player's currently drawn look when anything changed.</summary>
    internal static void OnWorldTick(ICharacterEditorHost host, Guid selectedMenuGuid)
    {
        if (host.IsDedicatedServer) return;
        var session = host.ClientWorldSession;
        var player = host.LocalPlayer;
        if (session == 0 || player.IsNone) return;

        bool shouldSample;
        int ticks;
        long worldStartMs;
        lock (Gate)
        {
            if (_worldSession != session)
            {
                _worldSession = session;
                _worldTicks = 0;
                _worldStartMs = NowUnixMs();
                Volatile.Write(ref _dirty, 1);
            }
            ticks = ++_worldTicks;
            worldStartMs = _worldStartMs;
            shouldSample = Interlocked.Exchange(ref _dirty, 0) != 0 || ticks == SettleTicksForEmpty;
        }
        if (!shouldSample) return;

        var guid = ResolveLocalCharacterGuid(host, player, selectedMenuGuid);
        if (guid == Guid.Empty) return;

        // On a hosted world, CharacterSidecar already saves exact Preset/mod-color IDs; avoid shadowing it with a
        // lossier drawn snapshot once the sidecar is current for this session.
        if (host.IsHosting)
        {
            var (sidecar, sidecarTs) = ReadSidecar(guid, out _);
            if (sidecar is not null && !sidecar.IsEmpty && sidecarTs >= worldStartMs) return;
        }

        var captured = Capture(host, player);
        if (captured.IsEmpty && ticks < SettleTicksForEmpty) return;
        Record(guid, captured);
    }

    internal static CacheEntry Capture(ICharacterEditorHost host, EntityId player)
    {
        var overlay = new LookOverlayValue();
        var parts = host.PartsOf(player);
        var extraParts = new Dictionary<string, uint>(StringComparer.OrdinalIgnoreCase);
        foreach (var (slot, item) in parts.Items)
        {
            if (slot == (uint)VisualSlot.Hair)
            {
                if (item != 0) overlay.Hair = item;
            }
            else if (slot == (uint)VisualSlot.Beard)
            {
                if (item != 0) overlay.Beard = item;
            }
            else if (slot is >= (uint)VisualSlot.BodyHead and <= (uint)VisualSlot.BodyFeet)
            {
                var idx = (int)(slot - (uint)VisualSlot.BodyHead);
                if (idx >= 0 && idx < VisualsNative.ExtraBodyPartSlots.Length)
                    extraParts[VisualsNative.ExtraBodyPartSlots[idx].ToString()] = item;
            }
        }
        if (extraParts.Count > 0) overlay.Parts = extraParts;

        if (parts.Draw is { } draw)
        {
            if (draw.Parts.Count > 0)
            {
                var places = new Dictionary<string, LookPlaceValue>(StringComparer.Ordinal);
                foreach (var row in draw.Parts)
                {
                    if (BodyPlaceCatalog.PlaceByNumber(row.Place) is not { } placeInfo) continue;
                    var colors = PlaceColors.From(in row);
                    places[placeInfo.Key] = new LookPlaceValue
                    {
                        Part = row.Item,
                        Colors = PlaceColors.Saved(colors),
                    };
                }
                if (places.Count > 0) overlay.Places = places;
            }
            if (draw.Regions.Count > 0)
            {
                var regions = new List<string>();
                foreach (var shapeHash in draw.Regions)
                    if (BodyPlaceCatalog.RegionByShape(shapeHash) is { } reg) regions.Add(reg.Key);
                if (regions.Count > 0) overlay.Regions = regions;
            }
        }

        // Shape + proportions + own bones: exact BodyShape on host, or reconstructed Height + per-joint BoneSizeRows + OwnBoneRows on
        // joined client.
        var shape = ReconstructDrawnShape(host);
        if (!shape.IsNormal) overlay.Shape = LookShapeValue.From(shape);

        var bodyColors = host.BodyColorsOf(player);
        if (bodyColors.HairColorId != 0) overlay.HairColor = bodyColors.HairColorId;
        if (bodyColors.BeardColorId != 0) overlay.BeardColor = bodyColors.BeardColorId;

        return new CacheEntry
        {
            Look = overlay.IsEmpty ? null : overlay,
            HideHair = parts.Items.TryGetValue((uint)VisualSlot.Hair, out var hair) && hair == 0,
            HideBeard = parts.Items.TryGetValue((uint)VisualSlot.Beard, out var beard) && beard == 0,
            SkinAbgr = bodyColors.SkinAbgr,
            EyeBrowAbgr = bodyColors.EyeBrowAbgr,
            EyeAbgr = bodyColors.EyeAbgr,
        };
    }

    private static BodyShape ReconstructDrawnShape(ICharacterEditorHost host)
    {
        if (host.IsHosting) return host.OwnShape;
        var drawn = host.OwnDrawnShape;
        if (drawn.IsGame) return BodyShape.Normal;
        var own = OwnBoneNames.Named(drawn.Own);
        if (drawn.Bones.Length == 0) return new BodyShape { Height = drawn.Height, OwnBones = own };
        var bones = new Dictionary<string, BoneSize>(drawn.Bones.Length, StringComparer.Ordinal);
        foreach (var row in drawn.Bones)
        {
            if (row.Joint is > 0 and < BodyBoneNames.Joints && BodyShape.Valid(row.Length) && BodyShape.Valid(row.Thickness))
                bones[$"j{row.Joint}"] = new BoneSize(row.Length, row.Thickness);
        }
        return new BodyShape
        {
            Height = drawn.Height,
            Proportions = bones.Count > 0 ? new BodyProportions { Bones = bones } : null,
            OwnBones = own,
        };
    }

    private static Guid ResolveLocalCharacterGuid(ICharacterEditorHost host, EntityId player, Guid selectedMenuGuid)
    {
        // ClientCharacter is the last server hello, which can be from another session.
        // The host can also identify the player directly. A joined client needs a confirmed local slot.
        if (host.IsHosting)
        {
            var id = host.IdentityOf(player).Key.Id;
            if (id != Guid.Empty) return id;
        }
        return selectedMenuGuid;
    }

    /// <summary>Updates the in-memory entry for <paramref name="characterId"/> and schedules one background write only if the
    /// drawn look actually changed.</summary>
    internal static void Record(Guid characterId, CacheEntry entry)
    {
        if (characterId == Guid.Empty) return;
        var key = characterId.ToString("N");
        lock (Gate)
        {
            EnsureLoadedLocked();
            _entries.TryGetValue(key, out var existing);
            if (existing is null ? entry.IsEmpty : existing.SameContent(entry)) return;
            // An explicit reset supersedes an older sidecar just like a new outfit.
            var copy = entry.Copy();
            copy.UpdatedUnixMs = NowUnixMs();
            _entries[key] = copy;
            TrimLocked();
            // Entries are replaced, never mutated. Only the dictionary needs a snapshot.
            _pending = new CacheFile { Entries = new(_entries, StringComparer.OrdinalIgnoreCase) };
            _pendingPath = FilePath;
            if (!_writerRunning)
            {
                _writerRunning = true;
                _writerTask = Task.Run(WriteLoop);
            }
        }
    }

    /// <summary>Reads the cached drawn entry for <paramref name="characterId"/> (null when none is cached).</summary>
    internal static CacheEntry? TryGet(Guid characterId)
    {
        if (characterId == Guid.Empty) return null;
        var key = characterId.ToString("N");
        lock (Gate)
        {
            EnsureLoadedLocked();
            return _entries.TryGetValue(key, out var entry) ? entry.Copy() : null;
        }
    }

    /// <summary>Resolves the newest look layer for displaying <paramref name="characterId"/> outside a world by comparing the
    /// client sidecar (<c>kiln/data/characters/&lt;id&gt;.json</c>) and <c>drawn.json</c> by timestamp (sidecar wins ties).</summary>
    internal static (LookOverlayValue? Overlay, DrawnBodyColors ExtraColors, bool HideHair, bool HideBeard,
        CharacterSidecar.Contents? Carried) ResolveForDisplay(Guid characterId)
    {
        if (characterId == Guid.Empty) return default;
        var (sidecar, sidecarTs) = ReadSidecar(characterId, out var carried);
        var d = TryGet(characterId);
        if (d is null || (sidecar is not null && sidecarTs >= d.UpdatedUnixMs))
            return (sidecar, DrawnBodyColors.None, false, false, carried);

        var extra = new DrawnBodyColors(
            d.SkinAbgr,
            d.EyeBrowAbgr,
            d.EyeAbgr,
            d.Look?.HairColor ?? 0u,
            d.Look?.BeardColor ?? 0u);
        return (d.Look, extra, d.HideHair, d.HideBeard, carried);
    }

    private static (LookOverlayValue? Overlay, long UpdatedUnixMs) ReadSidecar(Guid characterId, out CharacterSidecar.Contents? contents)
    {
        contents = null;
        if (SidecarReaderOverride is { } reader) return reader(characterId);
        try
        {
            contents = CharacterSidecar.TryLoad(characterId);
            if (contents is null) return (null, 0);
            if (!contents.Mods.TryGetValue(LiveAppearanceHost.Owner, out var keys) ||
                !keys.TryGetValue(LiveAppearanceHost.KeyName, out var json) ||
                string.IsNullOrWhiteSpace(json))
                return (null, contents.UpdatedUnixMs);
            var parsed = JsonSerializer.Deserialize<LookOverlayValue>(json, JsonOptions);
            if (parsed is null || parsed.Places?.ContainsValue(null!) == true || parsed.Regions?.Contains(null!) == true)
                return (null, contents.UpdatedUnixMs);
            return (parsed, contents.UpdatedUnixMs);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException or InvalidOperationException or ArgumentException)
        {
            return (null, 0);
        }
    }

    private static void EnsureLoadedLocked()
    {
        if (_loaded) return;
        _loaded = true;
        _entries.Clear();
        var path = FilePath;
        try
        {
            if (!File.Exists(path)) return;
            var raw = File.ReadAllBytes(path);
            if (raw.Length == 0 || raw.Length > 2 * 1024 * 1024) return;
            var parsed = JsonSerializer.Deserialize<CacheFile>(raw, JsonOptions);
            if (parsed is null || parsed.Format != FormatVersion || parsed.Entries is null) return;
            foreach (var (k, v) in parsed.Entries)
            {
                if (string.IsNullOrWhiteSpace(k) || !Guid.TryParseExact(k, "N", out _) || v is null || (v.IsEmpty && v.UpdatedUnixMs <= 0)) continue;
                if (v.Look is { } l && (l.Places?.ContainsValue(null!) == true || l.Regions?.Contains(null!) == true)) continue;
                _entries[k.ToLowerInvariant()] = v;
            }
            TrimLocked();
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException or InvalidOperationException or FormatException or NotSupportedException)
        {
            // Broken or unreadable drawn.json is ignored quietly.
            _entries.Clear();
        }
    }

    private static void TrimLocked()
    {
        while (_entries.Count > MaxEntries)
        {
            string? oldestKey = null;
            var oldestTs = long.MaxValue;
            foreach (var (k, v) in _entries)
            {
                if (v.UpdatedUnixMs < oldestTs)
                {
                    oldestTs = v.UpdatedUnixMs;
                    oldestKey = k;
                }
            }
            if (oldestKey is null) break;
            _entries.Remove(oldestKey);
        }
    }

    private static void WriteLoop()
    {
        while (true)
        {
            CacheFile? payload;
            string? path;
            lock (Gate)
            {
                payload = _pending;
                path = _pendingPath;
                _pending = null;
                _pendingPath = null;
                if (payload is null || string.IsNullOrEmpty(path))
                {
                    _writerRunning = false;
                    return;
                }
            }
            try
            {
                lock (FileGate)
                {
                    var dir = Path.GetDirectoryName(path);
                    if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                    var tmp = path + ".tmp";
                    File.WriteAllBytes(tmp, JsonSerializer.SerializeToUtf8Bytes(payload, JsonOptions));
                    File.Move(tmp, path, overwrite: true);
                    Interlocked.Increment(ref _writeCount);
                }
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidOperationException or JsonException or ArgumentException)
            {
                // Ignore disk errors quietly; cache stays in memory for the current session.
            }
        }
    }

    internal static void FlushPendingForTests()
    {
        while (true)
        {
            Task? pending;
            lock (Gate) pending = _writerTask;
            if (pending is null) return;
            pending.GetAwaiter().GetResult();
            lock (Gate)
            {
                if (!_writerRunning && _pending is null) return;
            }
        }
    }

    internal static void ResetForTests(string? pathOverride = null)
    {
        FlushPendingForTests();
        lock (Gate)
        {
            _entries.Clear();
            _loaded = false;
            _dirty = 1;
            _pending = null;
            _pendingPath = null;
            _writerRunning = false;
            _writerTask = null;
            _worldSession = 0;
            _worldTicks = 0;
            _worldStartMs = 0;
            PathOverride = pathOverride;
            SidecarReaderOverride = null;
            NowUnixMsOverride = null;
            Interlocked.Exchange(ref _writeCount, 0);
        }
    }
}
