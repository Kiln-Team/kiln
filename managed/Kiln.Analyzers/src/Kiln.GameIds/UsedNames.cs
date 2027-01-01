// SPDX-License-Identifier: MIT
using System;
using System.Collections.Generic;
using System.Threading;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;

namespace Kiln.GameIds;

/// <summary>
/// Every identifier that stands anywhere in a project's C# source. A build writes only the game names found here, so a mod's
/// dll holds what the mod names and not the game's whole lists. The rule asks for the word, not for what it means: a name
/// reached through an alias, <c>using static</c>, <c>nameof</c> or a doc comment's <c>cref</c> is there too, and the only
/// mistake it can make is to keep one name too many.
/// </summary>
internal sealed class UsedNames : IEquatable<UsedNames>
{
    private readonly HashSet<string> _names;

    private UsedNames(HashSet<string> names) => _names = names;

    public static UsedNames Of(Compilation compilation, CancellationToken ct)
    {
        var names = new HashSet<string>(StringComparer.Ordinal);
        foreach (var tree in compilation.SyntaxTrees)
            foreach (var token in tree.GetRoot(ct).DescendantTokens(descendIntoTrivia: true))   // trivia: crefs
                if (token.IsKind(SyntaxKind.IdentifierToken)) names.Add(token.ValueText);        // ValueText: without '@', escapes resolved
        return new UsedNames(names);
    }

    /// <param name="identifier">As it is written in C#; a keyword's '@' is ignored.</param>
    public bool Has(string identifier) => _names.Contains(identifier.Length > 0 && identifier[0] == '@' ? identifier.Substring(1) : identifier);

    public bool Equals(UsedNames? other) => other is not null && (ReferenceEquals(this, other) || _names.SetEquals(other._names));

    public override bool Equals(object? obj) => Equals(obj as UsedNames);

    public override int GetHashCode() => _names.Count;
}
