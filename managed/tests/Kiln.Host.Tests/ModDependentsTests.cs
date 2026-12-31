// SPDX-License-Identifier: MIT
// Context.Dependents: a mod lists the mods Kiln selected for this process that directly require it (non-optional entries
// in dependencies), in ordinal id order, and reads their files through the same ModFiles snapshots Kiln uses — in OnBoot,
// in OnLoad (before dependents load), and while the game runs.
using System.IO.Compression;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using Kiln.Host;
using Xunit;

namespace Kiln.Host.Tests;

/// <summary>Base mod for <see cref="ModDependentsTests"/>: reads <c>Context.Dependents</c> and each pack's
/// <c>extension.json</c> in both <see cref="OnBoot"/> and <see cref="OnLoad"/>, staging one combined boot definition.</summary>
public sealed class ExtensionBaseMod : Kiln.Mod
{
    public const string BootKey = "kiln.tests.dependents.boot";
    public const string LoadKey = "kiln.tests.dependents.load";
    public const string LoadedBeforeKey = "kiln.tests.dependents.loaded-before";

    private static string[] Snapshot(ModContext ctx)
    {
        var list = new List<string>();
        foreach (var pack in ctx.Dependents)
        {
            var has = pack.Files.Exists("extension.json");
            var raw = has ? Encoding.UTF8.GetString(pack.Files.ReadAllBytes("extension.json")) : "<missing>";
            list.Add($"{pack.Id}|{pack.Name}|{pack.Version}|{pack}|{pack.Files.DisplayName}|{has}|{raw}");
        }
        return list.ToArray();
    }

    public override void OnBoot(BootContext boot)
    {
        var lines = Snapshot(Context);
        AppDomain.CurrentDomain.SetData(BootKey, lines);
        var parts = new List<string>();
        foreach (var pack in Context.Dependents)
        {
            if (!pack.Files.Exists("extension.json")) continue;
            using var doc = JsonDocument.Parse(pack.Files.ReadAllBytes("extension.json"));
            var marker = doc.RootElement.GetProperty("marker").GetString() ?? "";
            var clip = doc.RootElement.TryGetProperty("clipGuid", out var g) ? g.GetString() ?? "" : "";
            parts.Add($"{pack.Id}:{marker}:{clip}");
        }
        var staged = BootDefinitions.For(boot).Define("combined", new StatusBlock
        {
            Name = "Combined Extensions",
            Description = string.Join(";", parts),
            Seconds = Math.Max(1, parts.Count),
        });
        if (!staged.Ok) throw new InvalidOperationException(staged.Reason);
    }

    public override void OnLoad()
    {
        var loadedAlready = Context.Dependents.Select(d => $"{d.Id}:{Mods.IsLoaded(d.Id)}").ToArray();
        AppDomain.CurrentDomain.SetData(LoadedBeforeKey, loadedAlready);
        AppDomain.CurrentDomain.SetData(LoadKey, Snapshot(Context));
    }
}

/// <summary>Boot mod that never reads <c>Context.Dependents</c> in <see cref="OnBoot"/>.</summary>
public sealed class SilentDependentsBaseMod : Kiln.Mod
{
    public override void OnBoot(BootContext boot)
    {
        var staged = BootDefinitions.For(boot).Define("alone", new StatusBlock { Name = "Alone", Seconds = 5 });
        if (!staged.Ok) throw new InvalidOperationException(staged.Reason);
    }
}

/// <summary>Boot mod that probes <see cref="ModFiles.Exists"/> and <see cref="ModFiles.Enumerate"/> on its dependents.</summary>
public sealed class ProbingDependentsBaseMod : Kiln.Mod
{
    public override void OnBoot(BootContext boot)
    {
        foreach (var pack in Context.Dependents)
        {
            _ = pack.Files.Exists("extension.json");
            _ = pack.Files.Enumerate("packs");
        }
        var staged = BootDefinitions.For(boot).Define("probed", new StatusBlock { Name = "Probed", Seconds = 2 });
        if (!staged.Ok) throw new InvalidOperationException(staged.Reason);
    }
}

public sealed class CookedPackBaseMod : Kiln.Mod
{
    public const string Asset = "assets/cooked/test.bin";

    public override void OnBoot(BootContext boot)
    {
        foreach (var pack in Context.Dependents)
        {
            using var input = pack.Files.Open(Asset);
            if (input.ReadByte() != 'a') throw new InvalidDataException("unexpected cooked file");
        }
        var staged = BootDefinitions.For(boot).Define("combined", new StatusBlock { Name = "Combined", Seconds = 2 });
        if (!staged.Ok) throw new InvalidOperationException(staged.Reason);
    }
}

/// <summary>Plain runtime mod (not a boot mod) for testing runtime load/reload/unload of dependents.</summary>
public sealed class RuntimeBaseMod : Kiln.Mod;

[Collection("boot generation")]  // BootGeneration, BootFingerprint and Capabilities are process-wide
public sealed class ModDependentsTests : ModsFixture
{
    private static string? _editDuringCommitPath;
    private static string? _editDuringCommitText;
    private readonly List<nint> _tables = [];

    [UnmanagedCallersOnly(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvCdecl)])]
    private static unsafe int Collecting(KilnBootCommitResultV1* result) { result->Status = BootPhase.StatusCollecting; result->Generation = 1; return KilnAbi.Ok; }

    [UnmanagedCallersOnly(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvCdecl)])]
    private static unsafe int Begin(ulong owner, KilnStr id, uint roles, ulong* generation) { *generation = 1; return KilnAbi.Ok; }

    [UnmanagedCallersOnly(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvCdecl)])]
    private static int Finish(ulong owner, ulong generation, uint accept) => KilnAbi.Ok;

    [UnmanagedCallersOnly(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvCdecl)])]
    private static unsafe int Accept(ulong owner, ulong gen, KilnStr kind, KilnStr key, KilnStr json, KilnBootStageResultV1* result) { result->Ok = 1; return KilnAbi.Ok; }

    [UnmanagedCallersOnly(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvCdecl)])]
    private static unsafe int Publish(ulong owner, ulong gen, KilnBootCommitResultV1* result)
    {
        if (_editDuringCommitPath is { } path && _editDuringCommitText is { } text)
            File.WriteAllText(path, text);
        result->Status = BootPhase.StatusPublished;
        result->Generation = 1;
        return KilnAbi.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvCdecl)])]
    private static unsafe int Committed(KilnStr id, KilnBootOwnerStateV1* result) { result->State = (uint)BootModState.Committed; return KilnAbi.Ok; }

    [UnmanagedCallersOnly(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvCdecl)])]
    private static unsafe int NoIssues(ulong gen, KilnBootIssueV1* issues, uint capacity, uint stride, uint* required) { *required = 0; return KilnAbi.Ok; }

    public ModDependentsTests() => ResetProcessState();

    public override unsafe void Dispose()
    {
        ResetProcessState();
        foreach (var t in _tables) NativeMemory.Free((void*)t);
        _tables.Clear();
        base.Dispose();
    }

    private static void ResetProcessState()
    {
        _editDuringCommitPath = null;
        _editDuringCommitText = null;
        AppDomain.CurrentDomain.SetData(ExtensionBaseMod.BootKey, null);
        AppDomain.CurrentDomain.SetData(ExtensionBaseMod.LoadKey, null);
        AppDomain.CurrentDomain.SetData(ExtensionBaseMod.LoadedBeforeKey, null);
        BootGeneration.ReadState = null;
        BootGeneration.Record(0, [], new Dictionary<string, IReadOnlyList<BootStaged>>());
        BootFingerprint.Publish(0, new Dictionary<string, string?>());
        Capabilities.Reset();
    }

    private unsafe void RunBootPhase(FakeHost host, ModManager mods)
    {
        var table = (KilnBootApi*)NativeMemory.AllocZeroed((nuint)sizeof(KilnBootApi));
        *table = new KilnBootApi
        {
            Size = (uint)sizeof(KilnBootApi), Version = 1, Status = &Collecting, BeginOwner = &Begin,
            FinishOwner = &Finish, Stage = &Accept, Commit = &Publish, OwnerState = &Committed, Issues = &NoIssues,
        };
        _tables.Add((nint)table);
        Capabilities.Report("mods.boot", CapabilityState.Available, CapabilityReason.None);
        BootPhase.Run((_, _) => (nint)table, 1, mods, host.Log);
    }

    private string InstallBase(Type modType, string id = "example-base", string version = "1.2.0", string side = "both", bool boot = true, string? folder = null)
    {
        var bootField = boot ? ", \"boot\": true" : "";
        var dir = WriteManifest(folder ?? id, $$"""
            {
              "id": "{{id}}",
              "name": "Example Base",
              "version": "{{version}}",
              "apiVersion": "0.2",
              "side": "{{side}}"{{bootField}},
              "entryAssembly": "Kiln.Host.Tests.dll",
              "entryType": "{{modType.FullName}}"
            }
            """);
        File.Copy(Path.Combine(AppContext.BaseDirectory, "Kiln.Host.Tests.dll"), Path.Combine(dir, "Kiln.Host.Tests.dll"), overwrite: true);
        return dir;
    }

    private string WriteDataFolder(string folder, string manifestJson, params (string RelativePath, string Content)[] files)
    {
        var dir = WriteManifest(folder, manifestJson);
        foreach (var (rel, content) in files)
        {
            var full = Path.Combine(dir, rel.Replace('/', Path.DirectorySeparatorChar));
            Directory.CreateDirectory(Path.GetDirectoryName(full)!);
            File.WriteAllText(full, content);
        }
        return dir;
    }

    private string WriteDataPackage(string archiveName, string manifestJson, params (string RelativePath, string Content)[] files)
    {
        var path = Path.Combine(ModsDir, archiveName);
        var staging = Path.Combine(Root, "pkg-" + Guid.NewGuid().ToString("N") + ".kiln");
        using (var zip = ZipFile.Open(staging, ZipArchiveMode.Create))
        {
            void Add(string name, string text)
            {
                using var stream = zip.CreateEntry(name, CompressionLevel.NoCompression).Open();
                var bytes = Encoding.UTF8.GetBytes(text);
                stream.Write(bytes, 0, bytes.Length);
            }
            Add(Manifest.FileName, manifestJson);
            foreach (var (rel, content) in files) Add(rel, content);
        }
        File.Move(staging, path, overwrite: true);
        return path;
    }

    private static string PackManifest(string id, string name, string version, string baseRange = ">=1.2.0", string side = "both",
        bool optional = false, string? extraDeps = null, string? incompatible = null)
    {
        var depValue = optional ? $$"""{ "version": "{{baseRange}}", "optional": true }""" : $"\"{baseRange}\"";
        var deps = $"\"example-base\": {depValue}" + (extraDeps is null ? "" : ", " + extraDeps);
        var inc = incompatible is null ? "" : $", \"incompatible\": {incompatible}";
        return $$"""
            {
              "id": "{{id}}",
              "name": "{{name}}",
              "version": "{{version}}",
              "apiVersion": "0.2",
              "side": "{{side}}",
              "dependencies": { {{deps}} }{{inc}}
            }
            """;
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void Boot_and_load_see_the_same_selected_direct_dependents_in_id_order(bool reversed)
    {
        const string clipA = "11111111-2222-3333-4444-555555555555";
        const string clipB = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
        var extAJson = $$"""{"marker":"alpha","clipGuid":"{{clipA}}"}""";
        var extBJson = $$"""{"marker":"beta","clipGuid":"{{clipB}}"}""";

        InstallBase(typeof(ExtensionBaseMod), folder: reversed ? "01-base" : "99-base");

        // Valid pair: one folder, one .kiln (with reversed discovery names on the second pass)
        WriteDataFolder(reversed ? "z-alpha" : "a-alpha", PackManifest("ext-alpha", "Alpha Pack", "1.0.0"), ("extension.json", extAJson));
        WriteDataPackage(reversed ? "a-beta.kiln" : "z-beta.kiln", PackManifest("ext-beta", "Beta Pack", "2.1.0"), ("extension.json", extBJson));

        // Disabled duplicate of ext-alpha (must never shadow or leak)
        var disabledDup = WriteDataFolder("00-alpha-disabled", PackManifest("ext-alpha", "Disabled Dup", "0.1.0"),
            ("extension.json", """{"marker":"disabled-dup"}"""));
        File.WriteAllText(Path.Combine(disabledDup, ".disabled"), "");

        // Enabled duplicate of ext-alpha sorting AFTER the winning folder (rejected as duplicate)
        WriteDataFolder("zz-alpha-dup", PackManifest("ext-alpha", "Second Dup", "0.2.0"),
            ("extension.json", """{"marker":"second-dup"}"""));

        // Mismatched base version (base is 1.2.0, requires >=2.0.0)
        WriteDataFolder("m-too-new", PackManifest("ext-too-new", "Too New", "1.0.0", baseRange: ">=2.0.0"),
            ("extension.json", """{"marker":"too-new"}"""));

        // Optional dependency (loads, must NOT appear in Context.Dependents)
        WriteDataFolder("m-optional", PackManifest("ext-optional", "Optional Pack", "1.0.0", optional: true),
            ("extension.json", """{"marker":"optional"}"""));

        // Unrelated mod (no dependency on example-base)
        WriteDataFolder("m-unrelated", """{ "id": "ext-unrelated", "name": "Unrelated", "version": "1.0.0", "apiVersion": "0.2", "side": "both" }""",
            ("extension.json", """{"marker":"unrelated"}"""));

        // Incompatible with ext-unrelated (refused by resolver)
        WriteDataFolder("m-incompatible", PackManifest("ext-incompat", "Incompatible", "1.0.0", incompatible: """{"ext-unrelated":"*"}"""),
            ("extension.json", """{"marker":"incompat"}"""));

        // Missing another required dependency (refused by resolver)
        WriteDataFolder("m-missing-other", PackManifest("ext-missing-other", "Missing Other", "1.0.0", extraDeps: "\"no-such-mod\": \">=1.0.0\""),
            ("extension.json", """{"marker":"missing-other"}"""));

        // Wrong side for a dedicated server
        WriteDataFolder("m-client-only", PackManifest("ext-client", "Client Only", "1.0.0", side: "client"),
            ("extension.json", """{"marker":"client-only"}"""));

        // Transitive dependent (depends on ext-alpha, not example-base directly)
        WriteDataFolder("m-transitive", """
            { "id": "ext-transitive", "name": "Transitive", "version": "1.0.0", "apiVersion": "0.2", "side": "both",
              "dependencies": { "ext-alpha": ">=1.0.0" } }
            """, ("extension.json", """{"marker":"transitive"}"""));

        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);

        Assert.Equal(BootModState.Committed, Mods.BootState("example-base").State);
        Assert.Equal(["statuses/combined"], Mods.BootState("example-base").Definitions);
        var bootLines = Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.BootKey));

        mods.LoadAll();

        var loadLines = Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.LoadKey));
        var loadedBefore = Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.LoadedBeforeKey));

        string[] expected =
        [
            $"ext-alpha|Alpha Pack|1.0.0|ext-alpha 1.0.0|Alpha Pack files|True|{extAJson}",
            $"ext-beta|Beta Pack|2.1.0|ext-beta 2.1.0|Beta Pack files|True|{extBJson}",
        ];
        Assert.Equal(expected, bootLines);
        Assert.Equal(expected, loadLines);
        // OnLoad saw both dependents BEFORE they loaded
        Assert.Equal(["ext-alpha:False", "ext-beta:False"], loadedBefore);
        // Afterwards both extensions loaded normally, optional/unrelated/transitive loaded, refused/skipped stayed out
        Assert.True(Mods.IsLoaded("ext-alpha"));
        Assert.True(Mods.IsLoaded("ext-beta"));
        Assert.True(Mods.IsLoaded("ext-optional"));
        Assert.True(Mods.IsLoaded("ext-unrelated"));
        Assert.True(Mods.IsLoaded("ext-transitive"));
        var tooNew = Mods.Get("ext-too-new");
        Assert.NotNull(tooNew);
        Assert.Equal(ModState.Failed, tooNew!.State);
        Assert.Contains("needs example-base >=2.0.0, found example-base 1.2.0", tooNew.Error);
        // Combined boot definition carries both markers and the second mod's clip GUID
        var committed = Assert.Single(BootGeneration.Committed("example-base"));
        Assert.Contains($"ext-alpha:alpha:{clipA}", committed.Json);
        Assert.Contains($"ext-beta:beta:{clipB}", committed.Json);
    }

    [Fact]
    public void Absent_extensions_give_an_empty_list_and_missing_base_gives_normal_dependency_error()
    {
        InstallBase(typeof(ExtensionBaseMod));
        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);
        mods.LoadAll();

        Assert.Empty(Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.BootKey)));
        Assert.Empty(Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.LoadKey)));
        Assert.Empty(mods.Find("example-base")!.ModContext.Dependents);

        // Missing base: normal explicit dependency error for the extension
        mods.UnloadAll("switch");
        Directory.Delete(Path.Combine(ModsDir, "example-base"), true);
        WriteDataFolder("ext-alone", PackManifest("ext-alone", "Alone", "1.0.0"), ("extension.json", """{"marker":"x"}"""));
        using var alone = NewManager(new FakeHost());
        alone.LoadAll();
        var entry = Mods.Get("ext-alone");
        Assert.NotNull(entry);
        Assert.Equal(ModState.Failed, entry!.State);
        Assert.Contains("missing dependency example-base >=1.2.0", entry.Error);
    }

    [Fact]
    public void Server_and_client_boot_fingerprints_match_with_same_packs_and_differ_when_a_pack_is_missing_or_changed()
    {
        const string clipA = "11111111-2222-3333-4444-555555555555";
        const string clipB = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
        var extA = $$"""{"marker":"alpha","clipGuid":"{{clipA}}"}""";
        var extB = $$"""{"marker":"beta","clipGuid":"{{clipB}}"}""";

        // Dedicated server: a-alpha (folder) + z-beta.kiln (.kiln)
        InstallBase(typeof(ExtensionBaseMod), folder: "base");
        WriteDataFolder("a-alpha", PackManifest("ext-alpha", "Alpha", "1.0.0"), ("extension.json", extA));
        WriteDataPackage("z-beta.kiln", PackManifest("ext-beta", "Beta", "2.1.0"), ("extension.json", extB));

        var serverHost = new FakeHost();
        string serverHash;
        using (var server = NewManager(serverHost, new ModManagerOptions { Side = ManifestSide.Server, KilnVersion = serverHost.Version, HasFeature = serverHost.HasFeature }))
        {
            RunBootPhase(serverHost, server);
            serverHash = BootFingerprint.Current()["example-base"];
        }
        Assert.Matches("^[0-9a-f]{64}$", serverHash);

        // Client with reversed discovery order AND swapped folder/.kiln formats
        ResetProcessState();
        Directory.Delete(Path.Combine(ModsDir, "a-alpha"), true);
        File.Delete(Path.Combine(ModsDir, "z-beta.kiln"));
        WriteDataPackage("z-alpha.kiln", PackManifest("ext-alpha", "Alpha", "1.0.0"), ("extension.json", extA));
        WriteDataFolder("a-beta", PackManifest("ext-beta", "Beta", "2.1.0"), ("extension.json", extB));

        var clientHost = new FakeHost();
        string clientSameHash;
        using (var client = NewManager(clientHost, new ModManagerOptions { Side = ManifestSide.Client, HostedServerMods = true, KilnVersion = clientHost.Version, HasFeature = clientHost.HasFeature }))
        {
            RunBootPhase(clientHost, client);
            clientSameHash = BootFingerprint.Current()["example-base"];
        }
        Assert.Equal(serverHash, clientSameHash);

        // Client missing ext-beta -> different boot hash
        ResetProcessState();
        Directory.Delete(Path.Combine(ModsDir, "a-beta"), true);
        string clientMissingHash;
        using (var client = NewManager(clientHost, new ModManagerOptions { Side = ManifestSide.Client, HostedServerMods = true, KilnVersion = clientHost.Version, HasFeature = clientHost.HasFeature }))
        {
            RunBootPhase(clientHost, client);
            clientMissingHash = BootFingerprint.Current()["example-base"];
        }
        Assert.NotEqual(serverHash, clientMissingHash);

        // Client with a changed ext-beta marker -> different boot hash
        ResetProcessState();
        WriteDataFolder("a-beta", PackManifest("ext-beta", "Beta", "2.1.0"),
            ("extension.json", $$"""{"marker":"beta-other","clipGuid":"{{clipB}}"}"""));
        string clientChangedHash;
        using (var client = NewManager(clientHost, new ModManagerOptions { Side = ManifestSide.Client, HostedServerMods = true, KilnVersion = clientHost.Version, HasFeature = clientHost.HasFeature }))
        {
            RunBootPhase(clientHost, client);
            clientChangedHash = BootFingerprint.Current()["example-base"];
        }
        Assert.NotEqual(serverHash, clientChangedHash);
    }

    [Fact]
    public void Changed_dependent_file_or_set_between_boot_and_load_requires_a_restart()
    {
        var baseDir = InstallBase(typeof(ExtensionBaseMod));
        var alphaDir = WriteDataFolder("ext-alpha", PackManifest("ext-alpha", "Alpha", "1.0.0"),
            ("extension.json", """{"marker":"alpha"}"""),
            ("unread.txt", "before"));
        WriteDataPackage("ext-beta.kiln", PackManifest("ext-beta", "Beta", "1.0.0"),
            ("extension.json", """{"marker":"beta"}"""));

        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);

        // Unrelated file change & JSON whitespace rewrite are NOT changes
        File.WriteAllText(Path.Combine(alphaDir, "unread.txt"), "after");
        File.WriteAllText(Path.Combine(alphaDir, "extension.json"), "{\r\n  // reformatted\r\n  \"marker\": \"alpha\"\r\n}\r\n");
        Assert.Null(mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir));

        // Changed folder extension.json between boot and load -> RestartRequiredBoot
        File.WriteAllText(Path.Combine(alphaDir, "extension.json"), """{"marker":"edited"}""");
        var editedWhy = mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir);
        Assert.StartsWith("RestartRequiredBoot:", editedWhy);
        Assert.Contains("ext-alpha/extension.json changed", editedWhy);

        // Put back -> loads cleanly again
        File.WriteAllText(Path.Combine(alphaDir, "extension.json"), """{"marker":"alpha"}""");
        Assert.Null(mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir));

        // Changed .kiln extension.json between boot and load (same version) -> RestartRequiredBoot
        WriteDataPackage("ext-beta.kiln", PackManifest("ext-beta", "Beta", "1.0.0"),
            ("extension.json", """{"marker":"beta-edited"}"""));
        var pkgWhy = mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir);
        Assert.StartsWith("RestartRequiredBoot:", pkgWhy);
        Assert.Contains("ext-beta/extension.json changed", pkgWhy);
        WriteDataPackage("ext-beta.kiln", PackManifest("ext-beta", "Beta", "1.0.0"),
            ("extension.json", """{"marker":"beta"}"""));
        Assert.Null(mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir));

        // Added extension -> RestartRequiredBoot
        var gammaDir = WriteDataFolder("ext-gamma", PackManifest("ext-gamma", "Gamma", "1.0.0"),
            ("extension.json", """{"marker":"gamma"}"""));
        var addedWhy = mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir);
        Assert.StartsWith("RestartRequiredBoot:", addedWhy);
        Assert.Contains("ext-gamma 1.0.0 added", addedWhy);
        Directory.Delete(gammaDir, true);

        // Version bump -> RestartRequiredBoot
        File.WriteAllText(Path.Combine(alphaDir, Manifest.FileName), PackManifest("ext-alpha", "Alpha", "1.1.0"));
        var versionWhy = mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir);
        Assert.StartsWith("RestartRequiredBoot:", versionWhy);
        Assert.Contains("ext-alpha 1.0.0 -> 1.1.0", versionWhy);
        File.WriteAllText(Path.Combine(alphaDir, Manifest.FileName), PackManifest("ext-alpha", "Alpha", "1.0.0"));

        // Disabled/removed extension -> RestartRequiredBoot (and LoadAll refuses the base)
        File.WriteAllText(Path.Combine(alphaDir, ".disabled"), "");
        mods.LoadAll();
        Assert.Null(mods.Find("example-base"));
        var baseEntry = Mods.Get("example-base");
        Assert.NotNull(baseEntry);
        Assert.Equal(ModState.Failed, baseEntry!.State);
        Assert.StartsWith("RestartRequiredBoot:", baseEntry.Error);
        Assert.Contains("ext-alpha 1.0.0 removed", baseEntry.Error);
    }

    [Fact]
    public void Probes_with_Exists_and_Enumerate_in_OnBoot_also_require_a_restart_when_files_appear()
    {
        var baseDir = InstallBase(typeof(ProbingDependentsBaseMod));
        var alphaDir = WriteDataFolder("ext-alpha", PackManifest("ext-alpha", "Alpha", "1.0.0"),
            ("packs/one.json", "{}"));

        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);
        Assert.Null(mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir));

        // Adding extension.json where Exists("extension.json") was false
        File.WriteAllText(Path.Combine(alphaDir, "extension.json"), "{}");
        var existsWhy = mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir);
        Assert.StartsWith("RestartRequiredBoot:", existsWhy);
        Assert.Contains("ext-alpha/extension.json added", existsWhy);
        File.Delete(Path.Combine(alphaDir, "extension.json"));

        // Adding a second file beneath an enumerated directory
        File.WriteAllText(Path.Combine(alphaDir, "packs", "two.json"), "{}");
        var enumWhy = mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir);
        Assert.StartsWith("RestartRequiredBoot:", enumWhy);
        Assert.Contains("ext-alpha/packs/two.json added", enumWhy);
    }

    [Fact]
    public void A_boot_mod_that_never_reads_Dependents_in_OnBoot_never_needs_a_restart_for_dependent_changes()
    {
        var baseDir = InstallBase(typeof(SilentDependentsBaseMod));
        var alphaDir = WriteDataFolder("ext-alpha", PackManifest("ext-alpha", "Alpha", "1.0.0"),
            ("extension.json", """{"marker":"alpha"}"""));

        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);

        // Edit, add and remove dependents: base never asked in OnBoot, so no restart refusal
        File.WriteAllText(Path.Combine(alphaDir, "extension.json"), """{"marker":"changed"}""");
        WriteDataFolder("ext-beta", PackManifest("ext-beta", "Beta", "1.0.0"), ("extension.json", """{"marker":"beta"}"""));
        Assert.Null(mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir));
        mods.LoadAll();
        Assert.NotNull(mods.Find("example-base"));
        Assert.Equal(["ext-alpha", "ext-beta"], mods.Find("example-base")!.ModContext.Dependents.Select(d => d.Id));
    }

    [Fact]
    public void A_dependent_file_changed_during_boot_marks_the_base_for_restart()
    {
        var baseDir = InstallBase(typeof(ExtensionBaseMod));
        var alphaDir = WriteDataFolder("ext-alpha", PackManifest("ext-alpha", "Alpha", "1.0.0"),
            ("extension.json", """{"marker":"before"}"""));
        _editDuringCommitPath = Path.Combine(alphaDir, "extension.json");
        _editDuringCommitText = """{"marker":"during-commit"}""";

        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);
        _editDuringCommitPath = null;

        Assert.True(host.Has("changed while the boot phase ran"), host.Dump());
        Assert.StartsWith("RestartRequiredBoot:", mods.BootLoadRefusal(Manifest.Read(baseDir), baseDir));
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void Client_hosted_server_dependents_follow_HostedServerMods_in_both_boot_and_load(bool hosted)
    {
        InstallBase(typeof(ExtensionBaseMod), side: "both");
        WriteDataFolder("ext-both", PackManifest("ext-both", "Both Pack", "1.0.0", side: "both"), ("extension.json", """{"marker":"both"}"""));
        WriteDataFolder("ext-srv", PackManifest("ext-srv", "Server Pack", "1.0.0", side: "server"), ("extension.json", """{"marker":"srv"}"""));

        var host = new FakeHost();
        using var mods = NewManager(host, new ModManagerOptions
        {
            Side = ManifestSide.Client, HostedServerMods = hosted, KilnVersion = host.Version, HasFeature = host.HasFeature,
        });
        RunBootPhase(host, mods);
        var bootIds = Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.BootKey))
            .Select(l => l.Split('|')[0]).ToArray();

        mods.LoadAll();
        var loadIds = Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.LoadKey))
            .Select(l => l.Split('|')[0]).ToArray();

        string[] expected = hosted ? ["ext-both", "ext-srv"] : ["ext-both"];
        Assert.Equal(expected, bootIds);
        Assert.Equal(expected, loadIds);
        Assert.Equal(expected, mods.Find("example-base")!.ModContext.Dependents.Select(d => d.Id));

        if (hosted)
        {
            Assert.Equal(["ext-srv"], mods.StartHosting());
            Assert.Equal(expected, mods.Find("example-base")!.ModContext.Dependents.Select(d => d.Id));
            Assert.Equal(["ext-srv"], mods.StopHosting("done"));
            Assert.Equal(expected, mods.Find("example-base")!.ModContext.Dependents.Select(d => d.Id));
        }
    }

    [Fact]
    public void Hosted_extension_that_also_needs_a_server_provider_is_selected_in_the_menu()
    {
        InstallBase(typeof(ExtensionBaseMod));
        WriteDataFolder("provider", """{"id":"provider","name":"Server","version":"1.0.0","apiVersion":"0.2","side":"server"}""");
        WriteDataFolder("ext", PackManifest("ext", "Both", "1.0.0", extraDeps: "\"provider\": \"*\""),
            ("extension.json", """{"marker":"hosted"}"""));
        var host = new FakeHost();
        using var mods = NewManager(host, new ModManagerOptions
        {
            Side = ManifestSide.Client, HostedServerMods = true, KilnVersion = host.Version, HasFeature = host.HasFeature,
        });
        RunBootPhase(host, mods);
        var boot = Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.BootKey));
        Assert.Single(boot);
        mods.LoadAll();
        Assert.False(host.Has("RestartRequiredBoot"), host.Dump());
        Assert.Equal(boot, Assert.IsType<string[]>(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.LoadKey)));
        var context = mods.Find("example-base")!.ModContext;
        Assert.Equal("ext", Assert.Single(context.Dependents).Id);
        Assert.Contains("ext", mods.StartHosting());
        Assert.Equal("ext", Assert.Single(context.Dependents).Id);
        mods.StopHosting("done");
        Assert.Equal("ext", Assert.Single(context.Dependents).Id);
    }

    [Theory]
    [InlineData("install", "pack 1.0.0 added")]
    [InlineData("update", "pack/extension.json changed")]
    [InlineData("upgrade", "pack 1.0.0 -> 2.0.0")]
    [InlineData("remove", "pack 1.0.0 removed")]
    public void A_running_boot_author_prevents_changing_just_its_pack(string action, string reason)
    {
        InstallBase(typeof(ExtensionBaseMod));
        void Pack(string version = "1.0.0", string marker = "before") =>
            WriteDataPackage("pack.kiln", PackManifest("pack", "Pack", version),
                ("extension.json", $$"""{"marker":"{{marker}}"}"""));
        if (action != "install") Pack();
        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);
        mods.LoadAll();
        var first = mods.Find("pack");
        if (action == "install") Pack();
        if (action == "update") Pack(marker: "after");
        if (action == "upgrade") Pack("2.0.0");
        var result = action switch
        {
            "install" => mods.Execute(ModOperation.Load, "pack.kiln"),
            "remove" => mods.Execute(ModOperation.Unload, "pack"),
            _ => mods.ReloadCore("pack"),
        };
        Assert.False(result.Ok, result.Message);
        Assert.StartsWith("RestartRequiredBoot:", result.Message);
        Assert.Contains("example-base", result.Message);
        Assert.Contains(reason, result.Message);
        Assert.Same(first, mods.Find("pack"));
        Assert.NotNull(mods.Find("example-base"));
    }

    [Fact]
    public void The_public_dependent_snapshot_cannot_be_rewritten_by_its_reader()
    {
        InstallBase(typeof(RuntimeBaseMod), boot: false);
        WriteDataFolder("pack", PackManifest("pack", "Pack", "1.0.0"));
        using var mods = NewManager(new FakeHost());
        mods.LoadAll();
        var context = mods.Find("example-base")!.ModContext;
        if (context.Dependents is IList<DependentMod> list)
            Assert.Throws<NotSupportedException>(() => list[0] = null!);
        Assert.Equal("pack", Assert.Single(context.Dependents).Id);
    }

    [UnsafeAccessor(UnsafeAccessorKind.Field, Name = "_packageChanges")]
    private static extern ref System.Collections.Concurrent.ConcurrentDictionary<string, long> Changes(ModManager manager);

    [Theory]
    [InlineData("install")]
    [InlineData("update")]
    [InlineData("rename")]
    [InlineData("remove")]
    public void Package_notifications_report_a_boot_change_only_once_and_a_fresh_start_accepts_it(string action)
    {
        InstallBase(typeof(ExtensionBaseMod));
        var manifest = PackManifest("pack", "Pack", "1.0.0");
        var path = Path.Combine(ModsDir, "pack.kiln");
        if (action != "install") WriteDataPackage("pack.kiln", manifest, ("extension.json", """{"marker":"before"}"""));
        var host = new FakeHost();
        using (var mods = NewManager(host))
        {
            RunBootPhase(host, mods);
            mods.LoadAll();
            var prior = mods.Find("pack");
            if (action is "remove" or "rename") File.Delete(path);
            if (action != "remove") WriteDataPackage(action == "rename" ? "pack-v2.kiln" : "pack.kiln", manifest,
                ("extension.json", """{"marker":"after"}"""));
            for (var i = 0; i < 2; i++)
            {
                Changes(mods)[path] = System.Diagnostics.Stopwatch.GetTimestamp() - System.Diagnostics.Stopwatch.Frequency;
                if (action == "rename") Changes(mods)[Path.Combine(ModsDir, "pack-v2.kiln")] = Changes(mods)[path];
                mods.ProcessRequests();
            }
            Assert.Same(prior, mods.Find("pack"));
            var line = Assert.Single(host.Lines, l => l.Contains("RestartRequiredBoot:"));
            Assert.Contains("example-base", line);
            Assert.Contains("pack", line);
            if (action == "rename") Assert.Contains("pack/extension.json changed", line);
            mods.UnloadAll("restart");
        }
        ResetProcessState();
        var next = new FakeHost();
        using var fresh = NewManager(next);
        RunBootPhase(next, fresh);
        fresh.LoadAll();
        Assert.False(next.Has("RestartRequiredBoot"), next.Dump());
        Assert.NotNull(fresh.Find("example-base"));
        Assert.Equal(action != "remove", fresh.Find("pack") != null);
        Assert.Equal(AppDomain.CurrentDomain.GetData(ExtensionBaseMod.BootKey) as string[],
            AppDomain.CurrentDomain.GetData(ExtensionBaseMod.LoadKey) as string[]);
    }

    [Fact]
    public void A_same_size_edit_to_a_large_unpacked_boot_input_is_seen_on_disk()
    {
        var dir = InstallBase(typeof(CookedPackBaseMod));
        WriteDataPackage("pack.kiln", PackManifest("pack", "Pack", "1.0.0"),
            (CookedPackBaseMod.Asset, new string('a', ModPackage.Block + 1)));
        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);
        var manifest = Manifest.Read(dir);
        Assert.Null(mods.BootLoadRefusal(manifest, dir));
        var files = mods.CurrentProcessSelected().Single(c => c.Manifest.Id == "pack").Files;
        var path = Path.Combine(files.PhysicalDirectory, CookedPackBaseMod.Asset);
        var time = File.GetLastWriteTimeUtc(path);
        File.SetAttributes(path, FileAttributes.Normal);
        using (var file = File.OpenWrite(path)) file.WriteByte((byte)'b');
        File.SetLastWriteTimeUtc(path, time);
        File.SetAttributes(path, FileAttributes.ReadOnly);
        var reason = mods.BootLoadRefusal(manifest, dir);
        Assert.StartsWith("RestartRequiredBoot:", reason);
        Assert.Contains("pack/" + CookedPackBaseMod.Asset + " changed", reason);
    }

    [Fact]
    public void A_replaced_disk_backed_pack_reports_once_and_keeps_only_the_accepted_tree_in_the_index()
    {
        InstallBase(typeof(CookedPackBaseMod));
        var manifest = PackManifest("pack", "Pack", "1.0.0");
        var path = WriteDataPackage("pack.kiln", manifest, (CookedPackBaseMod.Asset, new string('a', ModPackage.Block + 1)));
        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);
        mods.LoadAll();
        var files = Assert.Single(mods.Find("example-base")!.ModContext.Dependents).Files;
        Assert.True(File.Exists(Path.Combine(files.PhysicalDirectory, CookedPackBaseMod.Asset)));
        WriteDataPackage("pack.kiln", manifest, (CookedPackBaseMod.Asset, new string('b', ModPackage.Block + 1)));
        for (var i = 0; i < 2; i++)
        {
            Changes(mods)[path] = System.Diagnostics.Stopwatch.GetTimestamp() - System.Diagnostics.Stopwatch.Frequency;
            mods.ProcessRequests();
        }
        var line = Assert.Single(host.Lines, l => l.Contains("RestartRequiredBoot:"));
        Assert.Contains("pack/" + CookedPackBaseMod.Asset + " changed", line);
        Assert.Same(files, mods.Find("pack")!.ModContext.Files);
        using var stream = files.Open(CookedPackBaseMod.Asset);
        Assert.Equal((int)'a', stream.ReadByte());
        var file = ModFilesIndex.PathFor(Path.Combine(Root, "state"), Environment.ProcessId);
        using var index = JsonDocument.Parse(File.ReadAllText(file));
        var row = Assert.Single(index.RootElement.GetProperty("mods").EnumerateArray(), m => m.GetProperty("id").GetString() == "pack");
        Assert.Equal(files.PhysicalDirectory, row.GetProperty("directory").GetString());
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void A_refused_pack_does_not_enter_the_native_file_index(bool archive)
    {
        InstallBase(typeof(ExtensionBaseMod));
        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);
        mods.LoadAll();
        var manifest = PackManifest("pack", "Pack", "1.0.0");
        var path = archive ? WriteDataPackage("pack.kiln", manifest, (CookedPackBaseMod.Asset, new string('a', ModPackage.Block + 1)))
                           : WriteDataFolder("pack", manifest, (CookedPackBaseMod.Asset, "data"));
        Assert.False(mods.TryLoad(path, out var error));
        Assert.StartsWith("RestartRequiredBoot:", error);
        var file = ModFilesIndex.PathFor(Path.Combine(Root, "state"), Environment.ProcessId);
        Assert.True(File.Exists(file), host.Dump());
        using var index = JsonDocument.Parse(File.ReadAllText(file));
        Assert.DoesNotContain(index.RootElement.GetProperty("mods").EnumerateArray(), m => m.GetProperty("id").GetString() == "pack");
    }

    [Fact]
    public void A_running_boot_author_allows_updates_that_do_not_change_its_inputs()
    {
        InstallBase(typeof(ExtensionBaseMod));
        var manifest = PackManifest("pack", "Pack", "1.0.0");
        WriteDataPackage("pack.kiln", manifest, ("extension.json", """{"marker":"same"}"""));
        var host = new FakeHost();
        using var mods = NewManager(host);
        RunBootPhase(host, mods);
        mods.LoadAll();
        WriteDataPackage("pack.kiln", manifest, ("extension.json", """{"marker": "same"}"""), ("other.txt", "new"));
        var result = mods.ReloadCore("pack");
        Assert.True(result.Ok, result.Message);
        var optional = WriteDataFolder("optional", PackManifest("optional", "Optional", "1.0.0", optional: true));
        Assert.True(mods.TryLoad(optional, out var error), error);
        Assert.False(host.Has("RestartRequiredBoot"), host.Dump());
        Assert.Equal("pack", Assert.Single(mods.Find("example-base")!.ModContext.Dependents).Id);
    }

    [Fact]
    public void Runtime_load_reload_and_unload_update_Dependents_and_retire_old_package_views()
    {
        InstallBase(typeof(RuntimeBaseMod), boot: false);
        WriteDataPackage("ext-pkg.kiln", PackManifest("ext-pkg", "Pkg Pack", "1.0.0"),
            ("extension.json", """{"marker":"v1"}"""));

        var host = new FakeHost();
        using var mods = NewManager(host);
        mods.LoadAll();

        var baseMod = mods.Find("example-base")!;
        var firstList = baseMod.ModContext.Dependents;
        var v1 = Assert.Single(firstList);
        Assert.Equal("ext-pkg", v1.Id);
        Assert.Equal("1.0.0", v1.Version);
        Assert.Equal("""{"marker":"v1"}""", Encoding.UTF8.GetString(v1.Files.ReadAllBytes("extension.json")));

        // Late runtime load of a second dependent
        var lateDir = WriteDataFolder("ext-late", PackManifest("ext-late", "Late Pack", "1.0.0"),
            ("extension.json", """{"marker":"late"}"""));
        Assert.True(mods.TryLoad(lateDir, out var err), err);
        Assert.Equal(["ext-late", "ext-pkg"], baseMod.ModContext.Dependents.Select(d => d.Id));
        Assert.Single(firstList);  // earlier list snapshot stays immutable

        // Reloading the .kiln dependent updates Dependents without reloading the base, and retires v1's ModFiles
        WriteDataPackage("ext-pkg.kiln", PackManifest("ext-pkg", "Pkg Pack", "2.0.0"),
            ("extension.json", """{"marker":"v2"}"""));
        var reload = mods.ReloadCore("ext-pkg");
        Assert.True(reload.Ok, reload.Message);
        Assert.Same(baseMod, mods.Find("example-base"));
        var v2 = Assert.Single(baseMod.ModContext.Dependents, d => d.Id == "ext-pkg");
        Assert.Equal("2.0.0", v2.Version);
        Assert.Equal("""{"marker":"v2"}""", Encoding.UTF8.GetString(v2.Files.ReadAllBytes("extension.json")));
        var retired = Assert.Throws<IOException>(() => v1.Files.ReadAllBytes("extension.json"));
        Assert.Contains("not loaded any more", retired.Message);

        // Unloading a dependent removes it from Dependents while the base stays loaded
        Assert.True(mods.Unload("ext-late", out _));
        Assert.Equal(["ext-pkg"], baseMod.ModContext.Dependents.Select(d => d.Id));
    }
}
