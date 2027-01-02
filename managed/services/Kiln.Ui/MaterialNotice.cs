// SPDX-License-Identifier: MIT
// The game has room for 4,096 materials at once (8,192 in a start that needs more) and says nothing when it runs out: a model whose material finds no place is
// not drawn, and one without a texture feedback list stays blurry. kiln.assets sees it happen (material_places.cpp), writes
// it into kiln.log and keeps one notice for the player here: what is missing, and whose models it hits. One toast the first
// time a list is full, later ones only for mods that were not named yet, at most one a minute.
using System.Runtime.InteropServices;
using System.Text;

namespace Kiln;

internal static unsafe class MaterialNotice
{
    internal const double Seconds = 20;
    internal const int Ok = 0, BufferTooSmall = 5;
    private static int _started;

    /// <summary>KilnAssetsInternalApi up to material_notice (native/services/assets/kiln_assets_internal.h).</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct Table
    {
        public ServiceHeader Header;
        public fixed long Earlier[29];  // registry_generation to resource_owner
        public delegate* unmanaged[Cdecl]<byte*, nuint, nuint*, int> Next;
    }

    /// <summary>The next notice; null: none now. <paramref name="off"/>: none will ever come.</summary>
    internal static string? Read(out bool off)
    {
        var table = (Table*)Backend.Current.Service("kiln.internal.assets", 1);
        off = table == null || table->Header.Version != 1 || table->Header.Size < (uint)sizeof(Table) || table->Next == null;
        if (off) return null;
        var buffer = new byte[1024];
        for (var attempt = 0; attempt < 2; attempt++)
        {
            nuint length = 0;
            int rc;
            fixed (byte* p = buffer) rc = table->Next(p, (nuint)buffer.Length, &length);
            if (rc == Ok) return length == 0 ? null : Encoding.UTF8.GetString(buffer, 0, checked((int)length));
            off = rc != BufferTooSmall;
            if (off || length > 1 << 20) return null;
            buffer = new byte[checked((int)length + 1)];  // the notice stays until it was read
        }
        return null;
    }

    /// <summary>The toast for a notice, or null for one this Kiln.Ui does not know (pure: tests).</summary>
    internal static string? Text(string notice, Func<string, string> name)
    {
        var lines = notice.Split('\n');
        if (lines.Length < 3 || lines[0] is not ("models" or "textures") || lines[1] is not ("first" or "more")) return null;
        var mods = lines.Skip(3).Where(id => id.Length > 0).Select(name).Distinct(StringComparer.Ordinal).ToList();
        var names = string.Join(", ", mods.Take(ModStartNotice.NamesShown));
        if (mods.Count > ModStartNotice.NamesShown)
            names = KilnText.Plural("modstart.names_more", mods.Count - ModStartNotice.NamesShown, ("names", names));
        if (lines[2] == "others") names = names.Length == 0 ? KilnText.T("modelroom.others") : KilnText.T("modelroom.others_too", ("names", names));
        var text = KilnText.T("modelroom." + lines[0]) + "\n" + KilnText.T("modelroom." + lines[0] + "_why");
        if (names.Length > 0) text += "\n" + KilnText.T(lines[1] == "first" ? "modelroom.affected" : "modelroom.also", ("names", names));
        return text + "\n" + KilnText.T("modelroom.hint");
    }

    /// <summary>A mod's name by its id, from the Mods page's list; the id when it has none. A package that wrote into the game's files comes
    /// as eml:id or shroudforge:id (1.0.6), and one of Kiln's mods can have the same id: each keeps its own name.</summary>
    internal static Func<string, string> Names(IEnumerable<CatalogMod> parts)
    {
        Dictionary<string, string> mods = new(StringComparer.OrdinalIgnoreCase), packages = new(StringComparer.OrdinalIgnoreCase);
        foreach (var part in parts)
            if (!string.IsNullOrWhiteSpace(part.Name)) (part.Engine is "eml" or "shroudforge" ? packages : mods).TryAdd(part.Id, part.Name.Trim());
        return id =>
        {
            var (first, second) = (mods, packages);
            foreach (var kind in (ReadOnlySpan<string>)["eml:", "shroudforge:"])
                if (id.Length > kind.Length && id.StartsWith(kind, StringComparison.Ordinal)) (id, first, second) = (id[kind.Length..], packages, mods);
            return first.GetValueOrDefault(id) ?? second.GetValueOrDefault(id, id);
        };
    }

    public static void Start()
    {
        if (Interlocked.Exchange(ref _started, 1) != 0 || !OperatingSystem.IsWindows()) return;
        new Thread(Watch) { IsBackground = true, Name = "kiln material notice" }.Start();
    }

    private static void Watch()
    {
        try
        {
            for (; ; Thread.Sleep(1000))
            {
                var notice = Read(out var off);
                if (off) return;
                if (notice == null || Text(notice, Names(ModCatalog.Read(ModCatalog.Sources()).AllParts())) is not { } text) continue;
                UiEngine.AddToast(text, ToastKind.Warning, Seconds);
                UiEngine.Log(LogLevel.Info, "material notice shown (the line of kiln.assets names every mod)");
            }
        }
        catch (Exception e)
        {
            UiEngine.Log(LogLevel.Warn, "material notice: " + e.Message + " (kiln.log still says what the game had no room for)");
        }
    }
}
