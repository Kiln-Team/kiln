// SPDX-License-Identifier: MIT
using System.Text.Json;

namespace Kiln.Host;

internal enum ServerCookKind
{
    /// <summary>No cook recipe or cookable block files at all.</summary>
    None,
    /// <summary>Only client-only recipes/blocks (meshes, worn looks, regions, bone sets/clips, icons): a server never
    /// needs them and never refuses the mod for them.</summary>
    ClientOnly,
    /// <summary>Has recipes or blocks that a dedicated server needs cooked (impact programs, animations/bodies/visuals,
    /// voice-overs, or sound/cue index metadata).</summary>
    ServerNeeded,
}

internal enum ServerCookReason
{
    NotCooked,
    ModChanged,
    GameChanged,
    LastFailed,
    NewerKiln,
    FilesGone,
    RecipeUnreadable,
}

internal sealed record ServerCookJob(
    string Id,
    string Name,
    string Folder,
    string? PackagePath,
    string Identity,
    string? KilnRange,
    ServerCookReason Reason,
    ServerCookHash.CookedModRecord? Last,
    bool HasSoundBlocks,
    bool HasServerLooks,
    bool SoundsOnly,
    IReadOnlyList<string> Recipes,
    ServerCookInputs? Inputs = null);

internal sealed record ServerCookInspection(
    ServerCookKind Kind,
    ServerCookJob? DueJob,
    string? SkippedReason);

/// <summary>Classifies mods on a dedicated server (Point 1 &amp; Point 3): skips plain mods and purely client-only
/// recipes (meshes, worn looks, body regions, bone sets/clips) so servers without a due server cook do nothing and
/// never refuse a mod for client-only assets.</summary>
internal static class ServerCookAnalyzer
{
    internal const long MaxRecipeBytes = 32L << 20;
    private const int StreamBufferBytes = 64 * 1024;
    private const int MaxJsonTokenBytes = 4 << 20;
    private const string KilnKeptFrom = "0.2.0-dev.33.28";

    private static readonly JsonDocumentOptions JsonOptions = new()
    {
        CommentHandling = JsonCommentHandling.Skip,
        AllowTrailingCommas = true,
    };

    private static readonly JsonReaderOptions StreamJsonOptions = new()
    {
        CommentHandling = JsonCommentHandling.Skip,
        AllowTrailingCommas = true,
    };

    internal static string ReasonText(ServerCookReason reason) => reason switch
    {
        ServerCookReason.NotCooked => "it was not cooked for this server yet",
        ServerCookReason.ModChanged => "the mod changed since its last cook",
        ServerCookReason.GameChanged => "the server build changed since its last cook",
        ServerCookReason.LastFailed => "its last cook failed",
        ServerCookReason.NewerKiln => "it needs a newer Kiln than the one it was cooked with",
        ServerCookReason.FilesGone => "its cooked files are gone or were changed",
        ServerCookReason.RecipeUnreadable => "its cook recipe could not be read",
        _ => "a cook is due",
    };

    /// <summary>Point 1: one clear kiln.log line naming the mod, why its cook is due, and what the owner can do.</summary>
    internal static string FormatDueLine(ServerCookJob job, string action) =>
        $"cook: mod {job.Id}: cook is due ({ReasonText(job.Reason)}); {action}";

    /// <summary>Inspects one enabled server-side mod folder (or unpacked package folder) and decides whether a server
    /// cook is due.</summary>
    internal static ServerCookInspection Inspect(
        string gameDir,
        string modId,
        string modName,
        string folder,
        string? packagePath,
        bool packageShipsCooked,
        string? kilnRange,
        string? runtimeKilnVersion,
        string gameBuild,
        ServerCookHash.CookedStateDoc cookedState,
        ModPackage? package = null)
    {
        if (packagePath is not null && packageShipsCooked)
            return new ServerCookInspection(ServerCookKind.None, null, "package ships assets/cooked");

        if (ServerCookHash.IsLinkOrReparse(folder)) throw new IOException("the mod folder is a link");
        var recipes = FindRecipes(folder);
        var blocks = ScanBlocks(folder);
        if (recipes.Count == 0 && !blocks.HasAnyCookable)
            return new ServerCookInspection(ServerCookKind.None, null, null);

        var hasServerNeeded = blocks.HasServerBlocks || blocks.HasSoundBlocks;
        var hasNonSoundServer = blocks.HasServerBlocks;
        var hasClientOnly = blocks.HasClientOnlyLooks;
        var hasTopModelcook = false;
        var recipeHasBlockSounds = false;
        var assetsRecipePath = Path.Combine(folder, "assets", "cook.json");
        var inspectedRecipes = new List<InspectedRecipe>(recipes.Count);

        foreach (var r in recipes)
        {
            var info = InspectRecipe(folder, r);
            inspectedRecipes.Add(info);
            var rClass = info.Classification;
            if (rClass.TopTool == "modelcook") hasTopModelcook = true;
            if (rClass.ServerNeeded) hasServerNeeded = true;
            if (rClass.NonSoundServerNeeded) hasNonSoundServer = true;
            if (rClass.ClientOnly) hasClientOnly = true;
            if (info.HasBlockSounds && string.Equals(r, assetsRecipePath,
                OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal))
                recipeHasBlockSounds = true;
        }

        if (!hasServerNeeded)
        {
            return new ServerCookInspection(
                hasClientOnly ? ServerCookKind.ClientOnly : ServerCookKind.None,
                null,
                hasClientOnly ? "only client-only visuals/meshes/looks (not needed on a dedicated server)" : null);
        }

        var inputs = new ServerCookInputs(gameDir, folder, package);
        var identity = ServerCookHash.ModIdentity(folder, inputs);
        cookedState.Mods.TryGetValue(modId, out var last);
        var intact = true;
        var recipeUnreadable = false;
        var anyRecipeUnreadable = inspectedRecipes.Any(r => r.Status != RecipeReadStatus.Ok);
        if (last is { Ok: true } && last.Identity == identity && last.GameBuild == gameBuild)
        {
            var receipts = ServerCookHash.ReceiptsOf(gameDir, folder);
            if (receipts.Any(r => r.Files.Count > 0))
            {
                if (!receipts.All(r => ServerCookHash.AsMade(folder, r)))
                {
                    intact = false;
                }
                else
                {
                    var coverage = CheckRecipeCoverage(folder, inspectedRecipes, receipts, blocks);
                    if (coverage == RecipeCoverage.Missing) intact = false;
                    else if (coverage == RecipeCoverage.RecipeUnreadable) recipeUnreadable = true;
                }
            }
            else
            {
                intact = !hasNonSoundServer && !last.Files && !ServerCookHash.HasCookedFiles(folder);
            }
        }
        else if (anyRecipeUnreadable && (last is null || !last.Ok))
        {
            var receipts = ServerCookHash.ReceiptsOf(gameDir, folder);
            if (receipts.Any(r => r.Files.Count > 0) &&
                receipts.All(r => ServerCookHash.AsMade(folder, r)) &&
                CheckRecipeCoverage(folder, inspectedRecipes, receipts, blocks) == RecipeCoverage.RecipeUnreadable)
            {
                recipeUnreadable = true;
            }
        }

        var reason = NeedsCook(last, identity, gameBuild, kilnRange, runtimeKilnVersion, intact)
            ?? (recipeUnreadable ? (ServerCookReason?)ServerCookReason.RecipeUnreadable : null)
            ?? LeftOutByAnotherKiln(last, folder, runtimeKilnVersion);
        if (recipeUnreadable && reason is ServerCookReason.NotCooked or ServerCookReason.LastFailed)
            reason = ServerCookReason.RecipeUnreadable;

        if (reason is null)
            return new ServerCookInspection(ServerCookKind.ServerNeeded, null, null);

        var hasServerLooks = blocks.HasServerBodies && !hasTopModelcook;
        var job = new ServerCookJob(
            Id: modId,
            Name: string.IsNullOrWhiteSpace(modName) ? modId : modName,
            Folder: folder,
            PackagePath: packagePath,
            Identity: identity,
            KilnRange: kilnRange,
            Reason: reason.Value,
            Last: last,
            HasSoundBlocks: blocks.HasSoundBlocks || recipeHasBlockSounds,
            HasServerLooks: hasServerLooks,
            SoundsOnly: !hasNonSoundServer && (blocks.HasSoundBlocks || recipes.Count > 0),
            Recipes: recipes,
            Inputs: inputs);

        return new ServerCookInspection(ServerCookKind.ServerNeeded, job, null);
    }

    internal static bool RecipesCovered(string folder, IEnumerable<string> recipes, List<ServerCookHash.CookReceipt> receipts)
    {
        var inspected = new List<InspectedRecipe>();
        foreach (var path in recipes) inspected.Add(InspectRecipe(folder, path));
        return CheckRecipeCoverage(folder, inspected, receipts, ScanBlocks(folder)) == RecipeCoverage.Covered;
    }

    private enum RecipeCoverage { Covered, Missing, RecipeUnreadable }

    private static RecipeCoverage CheckRecipeCoverage(
        string folder,
        IReadOnlyList<InspectedRecipe> recipes,
        List<ServerCookHash.CookReceipt> receipts,
        BlocksScan blocks)
    {
        var left = blocks.HasServerBlocks ? LeftOut(folder) : [];
        bool Left(string kind) => left.Keys.Any(k => k.StartsWith(kind, StringComparison.Ordinal));
        if (blocks.HasServerAnimations && !Left("animation ") &&
            !receipts.Any(r => r.Tool == "animcook" && r.Files.Count > 0)) return RecipeCoverage.Missing;
        if (blocks.HasServerBodies && !Left("body ") &&
            !receipts.Any(r => r.Tool is "modelcook" or "modelcook.looks" && r.Files.Count > 0)) return RecipeCoverage.Missing;
        var anyUnreadable = false;
        foreach (var info in recipes)
        {
            if (!info.Classification.ServerNeeded) continue;
            if (info.Status != RecipeReadStatus.Ok)
            {
                anyUnreadable = true;
                continue;
            }
            var recipe = Path.GetRelativePath(folder, info.Path).Replace('\\', '/');
            bool Has(string tool) => receipts.Any(r => r.Recipe == recipe && r.Tool == tool && r.Files.Count > 0);
            // A top-level tool with only dispatched steps writes no report or receipt of its own.
            if (info.Classification.TopTool == "impact" || !info.StepsIsArray || info.StepCount == 0)
            {
                if (!Has(info.Classification.TopTool)) return RecipeCoverage.Missing;
                continue;
            }
            if (info.HasNonObjectStep) return RecipeCoverage.Missing;
            foreach (var tool in info.RequiredTools)
                if (!Has(tool)) return RecipeCoverage.Missing;
        }
        return anyUnreadable ? RecipeCoverage.RecipeUnreadable : RecipeCoverage.Covered;
    }

    internal static ServerCookReason? NeedsCook(
        ServerCookHash.CookedModRecord? last,
        string identity,
        string gameBuild,
        string? kilnRange,
        string? currentKiln,
        bool filesIntact)
    {
        if (last is null) return ServerCookReason.NotCooked;
        if (last.Identity != identity) return ServerCookReason.ModChanged;
        if (last.GameBuild != gameBuild) return ServerCookReason.GameChanged;
        if (!last.Ok) return ServerCookReason.LastFailed;
        if (kilnRange is not null && AsksNewerKilnThan(kilnRange, last.Kiln, currentKiln)) return ServerCookReason.NewerKiln;
        if (!filesIntact) return ServerCookReason.FilesGone;
        return null;
    }

    /// <summary>The animation and body blocks the cook went on without, "kind name" to the tools' reason
    /// (assets/cooked/left-out.json, tools/animcook/anicook/blocks.py).</summary>
    internal static Dictionary<string, string> LeftOut(string folder)
    {
        var said = new Dictionary<string, string>(StringComparer.Ordinal);
        var path = Path.Combine(folder, "assets", "cooked", "left-out.json");
        try
        {
            if (!File.Exists(path) || !ServerCookHash.PlainPathUnder(folder, path) || new FileInfo(path).Length > MaxRecipeBytes) return said;
            using var stream = File.OpenRead(path);
            using var doc = JsonDocument.Parse(stream, JsonOptions);
            if (doc.RootElement.ValueKind != JsonValueKind.Object) return said;
            foreach (var block in doc.RootElement.EnumerateObject())
                if (block.Value.ValueKind == JsonValueKind.String) said[block.Name] = block.Value.GetString()!;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException) { }
        return said;
    }

    private static ServerCookReason? LeftOutByAnotherKiln(ServerCookHash.CookedModRecord? last, string folder, string? currentKiln) =>
        last is not null && currentKiln is not null && last.Kiln != currentKiln &&
        File.Exists(Path.Combine(folder, "assets", "cooked", "left-out.json")) &&
        // An older server must not undo a newer launcher's cook on every start.
        !(last.Kiln is { } made && SemVersion.TryParse(made, out var by) &&
            SemVersion.TryParse(currentKiln, out var now) && by.CompareTo(now) >= 0)
            ? ServerCookReason.LastFailed
            : null;

    internal static bool AsksNewerKilnThan(string rangeText, string? cookedBy, string? currentKiln)
    {
        if (string.IsNullOrEmpty(currentKiln) || cookedBy == currentKiln) return false;
        if (!VersionRange.TryParse(rangeText, out var range, out _)) return false;
        if (!string.IsNullOrEmpty(cookedBy) && SemVersion.TryParse(cookedBy, out var by))
            return !range.SatisfiesKiln(by) && !range.AdmitsKilnBefore(by);
        return SemVersion.TryParse(KilnKeptFrom, out var kept) && !range.AdmitsKilnBefore(kept);
    }

    internal static List<string> FindRecipes(string modDir)
    {
        var list = new List<string>();
        try
        {
            foreach (var sub in Directory.EnumerateDirectories(modDir))
            {
                var name = Path.GetFileName(sub);
                if (name.StartsWith('.')) continue;
                var candidate = Path.Combine(sub, "cook.json");
                if (!File.Exists(candidate)) continue;
                if (!ServerCookHash.PlainPathUnder(modDir, candidate))
                    throw new InvalidDataException("a cook recipe is reached through a link");
                list.Add(candidate);
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        list.Sort(StringComparer.Ordinal);
        return list;
    }

    internal static string ReadRecipeTool(string recipePath)
    {
        if (new FileInfo(recipePath).Length > MaxRecipeBytes)
            throw new InvalidDataException("the recipe is too large to inspect safely");
        try
        {
            var topTool = "modelcook";
            using var input = File.OpenRead(recipePath);
            var buffer = new byte[StreamBufferBytes];
            var state = new JsonReaderState(StreamJsonOptions);
            var kept = 0;
            var totalRead = 0L;
            var firstChunk = true;
            var rootSeen = false;
            string? topProp = null;

            while (true)
            {
                var read = input.Read(buffer, kept, buffer.Length - kept);
                totalRead += read;
                if (totalRead > MaxRecipeBytes)
                    throw new InvalidDataException("the recipe is too large to inspect safely");
                var data = buffer.AsSpan(0, kept + read);
                if (firstChunk)
                {
                    firstChunk = false;
                    if (data.StartsWith("\uFEFF"u8)) data = data[3..];
                }
                var isFinal = read == 0;
                var reader = new Utf8JsonReader(data, isFinal, state);
                while (reader.Read())
                {
                    if (!rootSeen)
                    {
                        rootSeen = true;
                        if (reader.TokenType != JsonTokenType.StartObject)
                            throw new InvalidDataException("the recipe must be a JSON object");
                        continue;
                    }
                    var depth = reader.CurrentDepth;
                    if (depth == 1)
                    {
                        if (reader.TokenType == JsonTokenType.PropertyName)
                        {
                            topProp = reader.GetString();
                        }
                        else if (topProp is not null && reader.TokenType is not (JsonTokenType.EndObject or JsonTokenType.EndArray))
                        {
                            if (topProp == "tool")
                                topTool = reader.TokenType == JsonTokenType.String ? reader.GetString()! : "modelcook";
                            topProp = null;
                        }
                    }
                }
                if (isFinal) break;
                state = reader.CurrentState;
                var remainder = data[(int)reader.BytesConsumed..];
                remainder.CopyTo(buffer);
                kept = remainder.Length;
                if (kept == buffer.Length)
                {
                    if (kept >= (int)MaxRecipeBytes) throw new InvalidDataException("the recipe is too large to inspect safely");
                    Array.Resize(ref buffer, Math.Min(kept * 2, (int)MaxRecipeBytes));
                }
            }
            if (!rootSeen) throw new InvalidDataException("the recipe is empty");
            return topTool;
        }
        catch (Exception e) when (e is JsonException or InvalidOperationException)
        {
            throw new InvalidDataException($"the recipe is not valid JSON: {e.Message}", e);
        }
    }

    private enum RecipeReadStatus { Ok, TooLarge, Unreadable }

    private readonly record struct RecipeClassification(string TopTool, bool ServerNeeded, bool NonSoundServerNeeded, bool ClientOnly);

    private sealed record InspectedRecipe(
        string Path,
        RecipeReadStatus Status,
        RecipeClassification Classification,
        bool HasBlockSounds,
        bool StepsIsArray,
        int StepCount,
        bool HasNonObjectStep,
        IReadOnlyCollection<string> RequiredTools);

    private static InspectedRecipe InspectRecipe(string modDir, string recipePath)
    {
        static InspectedRecipe Fallback(string path, RecipeReadStatus status) => new(
            path, status, new RecipeClassification("modelcook", true, true, false),
            HasBlockSounds: false, StepsIsArray: false, StepCount: 0, HasNonObjectStep: false, RequiredTools: []);

        try
        {
            if (new FileInfo(recipePath).Length > MaxRecipeBytes)
                return Fallback(recipePath, RecipeReadStatus.TooLarge);

            using var input = File.OpenRead(recipePath);
            var buffer = new byte[StreamBufferBytes];
            var state = new JsonReaderState(StreamJsonOptions);
            var kept = 0;
            var totalRead = 0L;
            var firstChunk = true;
            var rootSeen = false;

            var topTool = "modelcook";
            var hasBlockSounds = false;
            var stepsIsArray = false;
            var stepCount = 0;
            var hasNonObjectStep = false;
            var explicitTools = new HashSet<string>(StringComparer.Ordinal);
            var hasDefaultToolStep = false;

            // Classification flags for steps with an explicit "tool" property
            var explicitServer = false;
            var explicitNonSound = false;
            var explicitClient = false;

            // Classification flags for steps inheriting topTool (order-independent if "tool" follows "steps")
            var defaultModelServer = false;
            var defaultModelClient = false;
            var defaultSoundNonSound = false;
            var defaultSoundClient = false;

            string? topProp = null;
            var inSteps = false;
            var inStepObj = false;
            string? stepProp = null;
            string? stepTool = null;
            var stepOp = "";
            string? stepSkeleton = null;
            var stepHasNonNullAttach = false;
            string? stepMaterials = null;
            string? stepStem = null;
            string? stepName = null;
            string? stepGltf = null;

            void ResetStep()
            {
                stepProp = null;
                stepTool = null;
                stepOp = "";
                stepSkeleton = null;
                stepHasNonNullAttach = false;
                stepMaterials = null;
                stepStem = null;
                stepName = null;
                stepGltf = null;
            }

            void FinalizeStep()
            {
                if (stepTool is not null)
                {
                    explicitTools.Add(stepTool);
                    if (stepTool is "animcook" or "impact")
                    {
                        explicitServer = true;
                        explicitNonSound = true;
                    }
                    else if (stepTool == "soundcook")
                    {
                        explicitServer = true;
                        if (stepOp == "voiceover") explicitNonSound = true;
                        else explicitClient = true;
                    }
                    else if (stepTool == "modelcook")
                    {
                        if (IsModelStepServerNeeded(modDir, stepOp, stepSkeleton, stepHasNonNullAttach, stepMaterials, stepStem, stepName, stepGltf))
                        {
                            explicitServer = true;
                            explicitNonSound = true;
                        }
                        else
                        {
                            explicitClient = true;
                        }
                    }
                    else
                    {
                        explicitServer = true;
                        explicitNonSound = true;
                    }
                }
                else
                {
                    hasDefaultToolStep = true;
                    if (stepOp == "voiceover") defaultSoundNonSound = true;
                    else defaultSoundClient = true;

                    if (IsModelStepServerNeeded(modDir, stepOp, stepSkeleton, stepHasNonNullAttach, stepMaterials, stepStem, stepName, stepGltf))
                        defaultModelServer = true;
                    else
                        defaultModelClient = true;
                }
            }

            while (true)
            {
                var read = input.Read(buffer, kept, buffer.Length - kept);
                totalRead += read;
                if (totalRead > MaxRecipeBytes)
                    return Fallback(recipePath, RecipeReadStatus.TooLarge);
                var data = buffer.AsSpan(0, kept + read);
                if (firstChunk)
                {
                    firstChunk = false;
                    if (data.StartsWith("\uFEFF"u8)) data = data[3..];
                }
                var isFinal = read == 0;
                var reader = new Utf8JsonReader(data, isFinal, state);
                while (reader.Read())
                {
                    if (!rootSeen)
                    {
                        rootSeen = true;
                        if (reader.TokenType != JsonTokenType.StartObject)
                            return Fallback(recipePath, RecipeReadStatus.Unreadable);
                        continue;
                    }
                    var depth = reader.CurrentDepth;
                    if (depth == 1)
                    {
                        if (inSteps && reader.TokenType == JsonTokenType.EndArray)
                        {
                            inSteps = false;
                            continue;
                        }
                        if (reader.TokenType == JsonTokenType.PropertyName)
                        {
                            topProp = reader.GetString();
                            if (topProp == "blockSounds") hasBlockSounds = true;
                        }
                        else if (topProp is not null && reader.TokenType is not (JsonTokenType.EndObject or JsonTokenType.EndArray))
                        {
                            if (topProp == "tool")
                            {
                                topTool = reader.TokenType == JsonTokenType.String ? reader.GetString()! : "modelcook";
                            }
                            else if (topProp == "steps")
                            {
                                stepsIsArray = reader.TokenType == JsonTokenType.StartArray;
                                inSteps = stepsIsArray;
                                stepCount = 0;
                                hasNonObjectStep = false;
                                explicitTools.Clear();
                                hasDefaultToolStep = false;
                                explicitServer = explicitNonSound = explicitClient = false;
                                defaultModelServer = defaultModelClient = false;
                                defaultSoundNonSound = defaultSoundClient = false;
                            }
                            topProp = null;
                        }
                    }
                    else if (inSteps && depth == 2)
                    {
                        if (reader.TokenType == JsonTokenType.StartObject)
                        {
                            stepCount++;
                            inStepObj = true;
                            ResetStep();
                        }
                        else if (reader.TokenType == JsonTokenType.EndObject && inStepObj)
                        {
                            FinalizeStep();
                            inStepObj = false;
                        }
                        else if (reader.TokenType is not (JsonTokenType.EndObject or JsonTokenType.EndArray))
                        {
                            stepCount++;
                            hasNonObjectStep = true;
                        }
                    }
                    else if (inStepObj && depth == 3)
                    {
                        if (reader.TokenType == JsonTokenType.PropertyName)
                        {
                            stepProp = reader.GetString();
                        }
                        else if (stepProp is not null && reader.TokenType is not (JsonTokenType.EndObject or JsonTokenType.EndArray))
                        {
                            switch (stepProp)
                            {
                                case "tool":
                                    stepTool = reader.TokenType == JsonTokenType.String ? reader.GetString() : null;
                                    break;
                                case "op":
                                    stepOp = reader.TokenType == JsonTokenType.String ? reader.GetString()! : "";
                                    break;
                                case "skeleton":
                                    stepSkeleton = reader.TokenType == JsonTokenType.String ? reader.GetString() : null;
                                    break;
                                case "attach":
                                    stepHasNonNullAttach = reader.TokenType != JsonTokenType.Null;
                                    break;
                                case "materials":
                                    stepMaterials = reader.TokenType == JsonTokenType.String ? reader.GetString() : null;
                                    break;
                                case "stem":
                                    stepStem = reader.TokenType == JsonTokenType.String ? reader.GetString() : null;
                                    break;
                                case "name":
                                    stepName = reader.TokenType == JsonTokenType.String ? reader.GetString() : null;
                                    break;
                                case "gltf":
                                    stepGltf = reader.TokenType == JsonTokenType.String ? reader.GetString() : null;
                                    break;
                            }
                            stepProp = null;
                        }
                    }
                }
                if (isFinal) break;
                state = reader.CurrentState;
                var remainder = data[(int)reader.BytesConsumed..];
                remainder.CopyTo(buffer);
                kept = remainder.Length;
                if (kept == buffer.Length)
                {
                    if (kept >= (int)MaxRecipeBytes)
                        return Fallback(recipePath, RecipeReadStatus.TooLarge);
                    Array.Resize(ref buffer, Math.Min(kept * 2, (int)MaxRecipeBytes));
                }
            }

            if (!rootSeen) return Fallback(recipePath, RecipeReadStatus.Unreadable);

            RecipeClassification classification;
            if (topTool == "impact")
            {
                classification = new RecipeClassification("impact", true, true, false);
            }
            else if (topTool == "animcook" && (!stepsIsArray || stepCount == 0) &&
                File.Exists(Path.Combine(Path.GetDirectoryName(recipePath)!, "player-states.json")))
            {
                classification = new RecipeClassification("animcook", true, true, false);
            }
            else if (!stepsIsArray)
            {
                classification = new RecipeClassification(topTool, topTool != "modelcook", topTool is not ("modelcook" or "soundcook"), topTool == "modelcook");
            }
            else
            {
                var serverNeeded = explicitServer || hasNonObjectStep;
                var nonSoundServer = explicitNonSound || hasNonObjectStep;
                var clientOnly = explicitClient;
                if (hasDefaultToolStep)
                {
                    if (topTool is "animcook" or "impact")
                    {
                        serverNeeded = true;
                        nonSoundServer = true;
                    }
                    else if (topTool == "soundcook")
                    {
                        serverNeeded = true;
                        if (defaultSoundNonSound) nonSoundServer = true;
                        if (defaultSoundClient) clientOnly = true;
                    }
                    else if (topTool == "modelcook")
                    {
                        if (defaultModelServer)
                        {
                            serverNeeded = true;
                            nonSoundServer = true;
                        }
                        if (defaultModelClient) clientOnly = true;
                    }
                    else
                    {
                        serverNeeded = true;
                        nonSoundServer = true;
                    }
                }
                classification = new RecipeClassification(topTool, serverNeeded, nonSoundServer, clientOnly);
            }

            if (hasDefaultToolStep) explicitTools.Add(topTool);
            return new InspectedRecipe(recipePath, RecipeReadStatus.Ok, classification, hasBlockSounds,
                stepsIsArray, stepCount, hasNonObjectStep, explicitTools);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException or InvalidOperationException)
        {
            // Malformed or unreadable cook.json: treat as server-needed so preflight logs why without claiming files were lost.
            return Fallback(recipePath, RecipeReadStatus.Unreadable);
        }
    }

    private static bool IsModelStepServerNeeded(
        string modDir,
        string op,
        string? skeleton,
        bool hasNonNullAttach,
        string? materials,
        string? stem,
        string? name,
        string? gltf)
    {
        if (op == "visual") return true;
        if (op == "model")
            return MayBeBodyStep(skeleton, hasNonNullAttach) || NeedsGltfMaterialsBlock(modDir, materials, stem, name, gltf);
        if (op is "worn" or "region" or "boneSet" or "boneClip") return false;
        // Unknown op: let the cook tool validate and diagnose it.
        return true;
    }

    /// <summary>Matches <c>tools/modelcook/cook/recipe.py::_may_be_a_body</c>: creature body models write
    /// <c>&lt;stem&gt;.model.json</c> metadata needed by Kiln.Blocks on both sides.</summary>
    private static bool MayBeBodyStep(string? skeleton, bool hasNonNullAttach)
    {
        if (skeleton is null) return false;
        if (skeleton == "@player") return false;
        if (skeleton.StartsWith('@') && hasNonNullAttach) return false;
        return true;
    }

    private static bool NeedsGltfMaterialsBlock(string modDir, string? materials, string? stem, string? name, string? gltf)
    {
        if (materials != "gltf") return false;
        var resolved = stem ?? name ?? (gltf is not null ? Path.GetFileNameWithoutExtension(gltf) : null);
        if (string.IsNullOrEmpty(resolved)) return true;
        if (resolved.IndexOfAny(['/', '\\', ':', '\0']) >= 0) return true;
        return !File.Exists(Path.Combine(modDir, "blocks", resolved + ".materials.json"));
    }

    private readonly record struct BlocksScan(bool HasServerAnimations, bool HasServerBodies, bool HasSoundBlocks, bool HasClientOnlyLooks)
    {
        public bool HasServerBlocks => HasServerAnimations || HasServerBodies;
        public bool HasAnyCookable => HasServerBlocks || HasSoundBlocks || HasClientOnlyLooks;
    }

    private static BlocksScan ScanBlocks(string modDir)
    {
        var blocksDir = Path.Combine(modDir, "blocks");
        if (!Directory.Exists(blocksDir)) return default;
        if (!ServerCookHash.PlainPathUnder(modDir, blocksDir)) throw new InvalidDataException("the blocks folder is a link");
        bool animations = false, bodies = false, sounds = false, looks = false;
        byte[]? buffer = null;
        foreach (var file in Directory.EnumerateFiles(blocksDir, "*.json"))
        {
            if (Path.GetFileName(file).StartsWith('.')) continue;
            if (ServerCookHash.IsLinkOrReparse(file)) throw new InvalidDataException("a blocks file is a link");
            try
            {
                // Block files may be large. Carry only the unfinished token and the relevant field names.
                using var input = File.OpenRead(file);
                buffer ??= new byte[64 * 1024];
                var state = new JsonReaderState(new() { CommentHandling = JsonCommentHandling.Skip, AllowTrailingCommas = true });
                string? section = null, field = null, nested = null;
                int kept = 0;
                while (true)
                {
                    var read = input.Read(buffer, kept, buffer.Length - kept);
                    var data = buffer.AsSpan(0, kept + read);
                    if (input.Position == data.Length && data.StartsWith("\uFEFF"u8)) data = data[3..];
                    var reader = new Utf8JsonReader(data, read == 0, state);
                    while (reader.Read())
                    {
                        var depth = reader.CurrentDepth;
                        if (reader.TokenType == JsonTokenType.PropertyName)
                        {
                            if (depth == 1) section = reader.GetString();
                            if (depth == 2)
                            {
                                if (section == "sounds") sounds = true;
                                if (section is "wornLooks" or "armorLooks" or "bodyPartLooks" or "placedLooks" or "bodyRegions" or
                                    "boneSets" or "boneClips" or "looks") looks = true;
                            }
                            if (depth == 3) field = reader.GetString();
                            if (depth == 4) nested = reader.GetString();
                        }
                        else if (reader.TokenType == JsonTokenType.String && !reader.ValueSpan.IsEmpty)
                        {
                            if (depth == 3 && section == "animations" && field == "clips") animations = true;
                            if (depth == 3 && section == "bodies" && field == "model") bodies = true;
                            if (depth == 4 && section is "creatures" or "npcs")
                            {
                                if (field == "animation" && nested == "clips") animations = true;
                                if (field == "body" && nested == "model") bodies = true;
                            }
                        }
                    }
                    if (read == 0) break;
                    state = reader.CurrentState;
                    var remainder = data[(int)reader.BytesConsumed..];
                    remainder.CopyTo(buffer);
                    kept = remainder.Length;
                    if (kept == buffer.Length)
                    {
                        if (kept >= MaxJsonTokenBytes) throw new InvalidDataException("a block value is too large to inspect safely");
                        Array.Resize(ref buffer, kept * 2);
                    }
                }
            }
            catch (JsonException) { } // The block loader diagnoses malformed JSON.
        }
        return new BlocksScan(animations, bodies, sounds, looks);
    }
}
