// SPDX-License-Identifier: MIT
using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.CompilerServices;
using Kiln.GameIds;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Diagnostics;

namespace Kiln.Analyzers;

/// <summary>The game's item, perk and template names from the local catalog (docs/kiln/modding/catalogs.md), the file
/// Kiln.GameIds.targets hands the compiler. Read at the first name a rule has to look up, and once per file for as long as
/// an editor keeps it.</summary>
internal static class GameCatalogNames
{
    private static readonly HashSet<string> Sections = new(StringComparer.Ordinal) { "items", "perks", "templates" };
    private static readonly ConditionalWeakTable<AdditionalText, Lazy<Dictionary<string, HashSet<string>>>> Files = new();

    /// <summary>The names of the section behind <paramref name="cls"/> (<c>GameItems</c>: <c>items</c>). Null when there is no
    /// readable catalog, it lacks the section, or KilnGameIds does not ask for it.</summary>
    public static HashSet<string>? Of(AnalyzerOptions options, string cls)
    {
        var section = cls.Substring("Game".Length);
        if (!Asked(options.AnalyzerConfigOptionsProvider.GlobalOptions, section)) return null;
        var provider = options.AnalyzerConfigOptionsProvider;
        // the first by path, as the generator takes it
        var file = options.AdditionalFiles
            .Where(f => provider.GetOptions(f).TryGetValue("build_metadata.AdditionalFiles.KilnCatalog", out var v) && string.Equals(v, "true", StringComparison.OrdinalIgnoreCase))
            .OrderBy(f => f.Path, StringComparer.Ordinal).FirstOrDefault();
        if (file is null) return null;
        var all = Files.GetValue(file, static f => new Lazy<Dictionary<string, HashSet<string>>>(() => Read(f))).Value;
        return all.TryGetValue(section.ToLowerInvariant(), out var names) ? names : null;
    }

    private static bool Asked(AnalyzerConfigOptions global, string section)
    {
        if (!global.TryGetValue("build_property.KilnGameIdsList", out var v) || string.IsNullOrWhiteSpace(v))
            global.TryGetValue("build_property.KilnGameIds", out v);
        return v is not null && v.Split(',', ';').Select(s => s.Trim())
            .Any(s => s.Equals("All", StringComparison.OrdinalIgnoreCase) || s.Equals(section, StringComparison.OrdinalIgnoreCase) || s.Equals("Game" + section, StringComparison.OrdinalIgnoreCase));
    }

    private static Dictionary<string, HashSet<string>> Read(AdditionalText file)
    {
        var found = new Dictionary<string, HashSet<string>>(StringComparer.Ordinal);
        try
        {
            var j = new MiniJson(file.GetText()?.ToString() ?? "{}");
            j.Object(key =>
            {
                if (key != "sections")
                {
                    j.SkipValue();
                    return;
                }
                j.Object(section =>
                {
                    if (!Sections.Contains(section))
                    {
                        j.SkipValue();
                        return;
                    }
                    var names = new HashSet<string>(StringComparer.Ordinal);
                    j.Array(() => j.Object(k =>
                    {
                        if (k != "name") j.SkipValue();
                        else if (j.Value() is string name) names.Add(name);
                    }));
                    found[section] = names;
                });
            });
        }
        catch (Exception)
        {
            found.Clear();   // an unreadable catalog is the generator's to report (KILN191)
        }
        return found;
    }
}
