// SPDX-License-Identifier: MIT
// The control folder's lines (kiln/control/<name>.cmd): the last argument of a command keeps its spaces (a mod folder, a
// test filter), quoted or not. kiln, the SDK and the VS Code extension write it without quotes.
using Xunit;

namespace Kiln.Host.Tests;

public sealed class ControlCommandTests
{
    [Theory]
    [InlineData("load My Mod", "load", "My Mod")]
    [InlineData("load My  Mod 1.2", "load", "My  Mod 1.2")]
    [InlineData("load \"My Mod\"", "load", "My Mod")]
    [InlineData("  load   My Mod  ", "load", "My Mod")]
    [InlineData("unload my mod", "unload", "my mod")]
    [InlineData("reload \"my mod\"", "reload", "my mod")]
    [InlineData("test my-mod Fishing gives a fish", "test", "my-mod", "Fishing gives a fish")]
    [InlineData("test my-mod \"Fishing gives a fish\"", "test", "my-mod", "Fishing gives a fish")]
    [InlineData("reload-test \"my mod\" 20", "reload-test", "my mod", "20")]
    [InlineData("reload-test my mod 20", "reload-test", "my mod", "20")]
    [InlineData("gate show items[Iron  Bar].name", "gate", "show", "items[Iron  Bar].name")]
    public void AnArgumentKeepsItsSpaces(string line, params string[] args) => Assert.Equal(args, ControlCommand.Split(line));

    [Theory]
    [InlineData("mods", "mods")]
    [InlineData("gc", "gc")]
    [InlineData("load my-mod", "load", "my-mod")]
    [InlineData("reload   my-mod", "reload", "my-mod")]
    [InlineData("test my-mod", "test", "my-mod")]
    [InlineData("test my-mod Name~Fish", "test", "my-mod", "Name~Fish")]
    [InlineData("reload-test my-mod 20", "reload-test", "my-mod", "20")]
    [InlineData("reload-test my-mod", "reload-test", "my-mod")]
    [InlineData("refresh-metadata --all", "refresh-metadata", "--all")]
    [InlineData("gate report", "gate", "report")]
    [InlineData("gate show items[\"Iron\"].name", "gate", "show", "items[\"Iron\"].name")]
    [InlineData("load \"half", "load", "\"half")]
    [InlineData("load", "load")]
    [InlineData("")]
    public void OtherLinesSplitAsBefore(string line, params string[] args) => Assert.Equal(args, ControlCommand.Split(line));

    [Fact]
    public void AFileThatIsStillEmptyIsReadLater()
    {
        var file = Path.GetTempFileName();
        try
        {
            Assert.Null(ControlCommand.Read(file));  // just made: its line comes in a moment
            File.WriteAllText(file, "reload my-mod\n");
            Assert.Equal("reload my-mod", ControlCommand.Read(file));
            File.WriteAllText(file, "");
            File.SetLastWriteTimeUtc(file, DateTime.UtcNow.AddMinutes(-1));
            Assert.Equal("", ControlCommand.Read(file));  // nobody writes it any more: answered as an empty command
        }
        finally { File.Delete(file); }
    }
}
