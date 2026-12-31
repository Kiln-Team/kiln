// SPDX-License-Identifier: MIT
using System.Text.Json.Nodes;
using Xunit;

namespace Kiln.BlockTests;

/// <summary>Unchanged block reports are not rewritten on subsequent game starts, preserving file mtime and avoiding
/// unnecessary disk writes and launcher re-indexing; real changes still rewrite atomically.</summary>
public sealed class BlockReportWriteTests : IDisposable
{
    private readonly string _root = Directory.CreateTempSubdirectory("kiln-block-report-write").FullName;
    private readonly bool _wasInline = OffTickPoller.InlineForTests;

    public BlockReportWriteTests() => OffTickPoller.InlineForTests = true;

    public void Dispose()
    {
        OffTickPoller.InlineForTests = _wasInline;
        try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
    }

    [Fact]
    public void WriteIfChanged_skips_unchanged_report_and_rewrites_on_content_change()
    {
        var mod = new ModBlocks("steady-mod", 1);
        mod.Lowered["alpha"] = new JsonObject { ["item"] = "steady-mod.alpha" };
        var path = Path.Combine(_root, "data", "blocks", "steady-mod.json");

        var first = BlockRuntime.FormatReport(mod);
        OffTickWriter.WriteIfChanged(path, first);
        Assert.True(File.Exists(path));

        var oldTime = new DateTime(2026, 1, 1, 0, 0, 0, DateTimeKind.Utc);
        File.SetLastWriteTimeUtc(path, oldTime);

        // Next boot produces identical report bytes -> file must not be rewritten.
        var again = BlockRuntime.FormatReport(mod);
        Assert.Equal(first, again);
        OffTickWriter.WriteIfChanged(path, again);
        Assert.Equal(oldTime, File.GetLastWriteTimeUtc(path));

        // Real block change -> file is rewritten with the new content.
        mod.Lowered["beta"] = new JsonObject { ["item"] = "steady-mod.beta" };
        var updated = BlockRuntime.FormatReport(mod);
        OffTickWriter.WriteIfChanged(path, updated);
        Assert.True(File.GetLastWriteTimeUtc(path) > oldTime);
        Assert.Contains("\"beta\"", File.ReadAllText(path), StringComparison.Ordinal);
    }

    [Fact]
    public void FormatReport_sorts_equal_key_programs_deterministically()
    {
        var mod = new ModBlocks("prog-mod", 1);
        var g1 = Guid.Parse("00000000-0000-0000-0000-000000000002");
        var g2 = Guid.Parse("00000000-0000-0000-0000-000000000001");
        mod.Programs[g1] = ("same.key", Array.Empty<byte>(), "listing-b");
        mod.Programs[g2] = ("same.key", Array.Empty<byte>(), "listing-a");

        var modRev = new ModBlocks("prog-mod", 1);
        modRev.Programs[g2] = ("same.key", Array.Empty<byte>(), "listing-a");
        modRev.Programs[g1] = ("same.key", Array.Empty<byte>(), "listing-b");

        Assert.Equal(BlockRuntime.FormatReport(mod), BlockRuntime.FormatReport(modRev));
    }
}
