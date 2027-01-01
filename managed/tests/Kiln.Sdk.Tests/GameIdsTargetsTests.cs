// SPDX-License-Identifier: MIT
// Kiln.GameIds.targets: an editor's design-time build asks the generator for every name of the catalog (completion), a real
// build does not, and what tells them apart is no build property: those go through one generated .editorconfig in obj/ that
// both write, so a build in a terminal would have taken the names from the open editor.
using System.Text.Json.Nodes;
using Xunit;

namespace Kiln.SdkTests;

public sealed class GameIdsTargetsTests
{
    private const string Editor = "Kiln.GameIds.Editor.globalconfig";

    private static (string[] Configs, string[] Visible, string Keep) Evaluate(string properties, params string[] args)
    {
        var dir = Directory.CreateTempSubdirectory("kiln-gameids-").FullName;
        try
        {
            var project = Path.Combine(dir, "stub.proj");
            File.WriteAllText(project, $"""
                <Project>
                  <PropertyGroup><KilnCatalog>{dir}</KilnCatalog>{properties}</PropertyGroup>
                  <Import Project="{Path.Combine(AppContext.BaseDirectory, "Kiln.GameIds.targets")}" />
                </Project>
                """);
            var (code, text) = StubMsBuild.Run(project, ["-getProperty:KilnGameIdsKeepUnused", "-getItem:EditorConfigFiles", "-getItem:CompilerVisibleProperty", .. args]);
            Assert.True(code == 0, text);
            var json = JsonNode.Parse(text[text.IndexOf('{')..])!;
            string[] Items(string name) => json["Items"]?[name]?.AsArray().Select(i => i!["Identity"]!.GetValue<string>()).ToArray() ?? [];
            return (Items("EditorConfigFiles"), Items("CompilerVisibleProperty"), json["Properties"]!["KilnGameIdsKeepUnused"]!.GetValue<string>());
        }
        finally
        {
            Directory.Delete(dir, true);
        }
    }

    [Theory]
    [InlineData("DesignTimeBuild")]            // Visual Studio, VS Code, Roslyn's workspaces
    [InlineData("JetBrainsDesignTimeBuild")]   // Rider
    [InlineData("SkipCompilerExecution")]      // whoever only asks for the compiler's inputs
    public void AnEditorGetsEveryName(string property)
    {
        var (configs, visible, _) = Evaluate("", $"-p:{property}=true");
        var config = Assert.Single(configs);
        Assert.EndsWith(Editor, config);
        Assert.True(File.Exists(config), config);
        Assert.DoesNotContain(property, visible);
        var lines = File.ReadAllLines(config);
        Assert.Contains("is_global = true", lines);
        Assert.Contains("kiln_game_ids_editor = true", lines);   // GameIdsGenerator.EditorKey
    }

    [Fact]
    public void ABuildDoesNot()
    {
        var (configs, visible, keep) = Evaluate("", "-p:BuildingInsideVisualStudio=true");   // a real build in the editor too
        Assert.Empty(configs);
        Assert.Contains("KilnGameIdsKeepUnused", visible);
        Assert.Equal("false", keep);
        Assert.Equal("true", Evaluate("<KilnGameIdsKeepUnused>true</KilnGameIdsKeepUnused>").Keep);
    }

    [Fact]
    public void NoneAddsNothing() => Assert.Empty(Evaluate("<KilnGameIds>None</KilnGameIds>", "-p:DesignTimeBuild=true").Configs);
}
