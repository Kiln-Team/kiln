// SPDX-License-Identifier: MIT
namespace Kiln.Host;

/// <summary>Splits a line of the control folder (<c>kiln/control/&lt;name&gt;.cmd</c>) into the command and its arguments.</summary>
internal static class ControlCommand
{
    /// <summary>The command's last argument is the rest of the line, so a mod folder or a test filter keeps its spaces (the
    /// writers, <c>kiln</c> and the VS Code extension among them, put no quotes around it). An argument may stand in double
    /// quotes. The other commands' lines split at every space.</summary>
    internal static string[] Split(string command)
    {
        var rest = command.Trim(' ');
        var name = Next(ref rest);
        switch (name)
        {
            case "load" or "unload" or "reload" or "refresh-metadata":
                return rest.Length == 0 ? [name] : [name, Unquoted(rest)];
            case "test" or "gate":  // test <id> [filter], gate show <ref>, gate report
            {
                if (rest.Length == 0) return [name];
                var first = Next(ref rest);
                return rest.Length == 0 ? [name, first] : [name, first, Unquoted(rest)];
            }
            case "reload-test" when rest.LastIndexOf(' ') is > 0 and var last:  // reload-test <id> <n>
                return [name, Unquoted(rest[..last].TrimEnd(' ')), rest[(last + 1)..]];
            default:
                return command.Split(' ', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        }
    }

    /// <summary>The text of a waiting .cmd file, or null when its writer has made the file but not written it yet: MSBuild
    /// (<c>KilnReload</c>) does both in the open file, and on Linux nothing keeps a reader out meanwhile.</summary>
    internal static string? Read(string file)
    {
        var text = File.ReadAllText(file).Trim();
        return text.Length == 0 && DateTime.UtcNow - File.GetLastWriteTimeUtc(file) < TimeSpan.FromSeconds(5) ? null : text;
    }

    /// <summary>Takes the first argument off <paramref name="rest"/>: up to the closing quote when it stands in quotes, else up to the next space.</summary>
    private static string Next(ref string rest)
    {
        var end = rest.StartsWith('"') ? rest.IndexOf("\" ", 1, StringComparison.Ordinal) + 1 : 0;
        if (end == 0) end = rest.StartsWith('"') && rest.EndsWith('"') ? rest.Length : rest.IndexOf(' ');
        if (end < 0) end = rest.Length;
        var first = rest[..end];
        rest = rest[end..].TrimStart(' ');
        return Unquoted(first);
    }

    private static string Unquoted(string s) => s.Length > 2 && s[0] == '"' && s[^1] == '"' ? s[1..^1] : s;
}
