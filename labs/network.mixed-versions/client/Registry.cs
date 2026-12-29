// SPDX-License-Identifier: MIT
// Only the native game is absent. Record what the real ContentSync installs, including
// the definition bodies. A fresh process owns these tables for its entire lifetime.
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Kiln;

sealed unsafe class Registry : IKilnBackend
{
    public string Version => typeof(NetEngine).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()!.InformationalVersion;
    public bool IsTickThread => true;
    public bool OnServerWorldThread => false;
    public bool HasFeature(string name) => name == "content.new";
    public void Log(ulong owner, LogLevel level, string text) => Console.WriteLine($"{level} {text}");
    public ulong OwnerCreate(string id) => 77;
    readonly Dictionary<string, nint> tables = new();
    public nint Service(string name, uint minVersion) => tables.GetValueOrDefault(name);
    static string local = "[]";
    public static bool Ready;
    static readonly Dictionary<Guid, JsonObject> items = new(), recipes = new(), buffs = new();
    static readonly Dictionary<Guid, byte[]> programs = new();

    public static bool Installed => items.Count > 0 && recipes.Count > 0 && buffs.Count > 0 && programs.Count > 0;

    public void Install(IEnumerable<string> guids)
    {
        local = JsonSerializer.Serialize(guids.Select(guid => new { section = "buffs", guid, name = "local." + guid,
            @base = "x", mod = "local", owner = "local", state = "registered" }));
        var gd = (GameDataNative.BuffTable*)NativeMemory.AllocZeroed((nuint)sizeof(GameDataNative.BuffTable));
        gd->V1.Header = new() { Size = (uint)sizeof(GameDataNative.BuffTable), Version = GameDataNative.Version };
        gd->V1.Definitions = &Definitions;
        gd->BuffBudget = &Budget;
        tables[GameDataNative.Service] = (nint)gd;
        var assets = (SyncPrograms.AssetsTable*)NativeMemory.AllocZeroed((nuint)sizeof(SyncPrograms.AssetsTable));
        assets->Header = new() { Size = (uint)sizeof(SyncPrograms.AssetsTable), Version = 1 };
        assets->ResourceData = &NoStockProgram;
        assets->ResourcePut = &Put;
        assets->RevertOwner = &Release;
        tables["kiln.assets"] = (nint)assets;
        var t = (ContentNative.Table*)NativeMemory.AllocZeroed((nuint)sizeof(ContentNative.Table));
        t->Header = new() { Size = (uint)sizeof(ContentNative.Table), Version = 4 };
        t->GetStatus = &Status;
        t->ExportChanges = &Export;
        t->ApplyJson = &Apply;
        t->Find = &Find;
        t->RevertOwner = &Revert;
        t->UndefineOwner = &Undefine;
        t->LabelOwner = &Label;
        t->Define = &Define;
        t->Definitions = &Empty;
        // As in ContentJoinTests, install only the table. Do not start a game world's service ticks.
        typeof(Content).GetField("_table", BindingFlags.NonPublic | BindingFlags.Static)!
            .SetValue(null, Pointer.Box(t, typeof(ContentNative.Table*)));
    }

    static int Copy(string text, byte* dst, nuint cap, nuint* size)
    {
        var bytes = Encoding.UTF8.GetBytes(text);
        *size = (nuint)bytes.Length;
        if (*size >= cap) return ContentNative.BufferTooSmall;
        bytes.CopyTo(new Span<byte>(dst, bytes.Length));
        dst[bytes.Length] = 0;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Status(ContentNative.Status* s) { s->Ready = (byte)(Ready ? 1 : 0); s->Generation = 1; return 0; }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Budget(KilnCapacityInfo* o)
    {
        o->Readiness = 1;
        o->Flags = KilnCapacityInfo.FlagProcess | KilnCapacityInfo.FlagExpanded | KilnCapacityInfo.FlagReady;
        o->Capacity = 4096;
        o->WorldKind = KilnCapacityInfo.NoWorldKind;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Empty(byte* dst, nuint cap, nuint* size) => Copy("[]", dst, cap, size);

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Definitions(byte* dst, nuint cap, nuint* size) => Copy(local, dst, cap, size);

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Export(uint kinds, byte* dst, nuint cap, nuint* size) => Copy("{\"format\":1,\"@fields\":0}", dst, cap, size);

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Define(ulong owner, uint kind, NativeStr body, byte* dst, nuint cap, nuint* size)
    {
        try
        {
            var definition = JsonNode.Parse(body.ToString())!.AsObject();
            Console.WriteLine($"DEFINE {(ContentKind)kind} {body}");
            var into = (ContentKind)kind == ContentKind.Items ? items : recipes;
            into[Guid.Parse((string)definition["guid"]!)] = definition;
            return Copy("{}", dst, cap, size);
        }
        catch (Exception e) { Console.WriteLine(e); return 1; }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Apply(ulong owner, NativeStr body, NativeStr source, byte* dst, nuint cap, nuint* size)
    {
        try
        {
            Console.WriteLine($"APPLY {source} {body}");
            var doc = JsonNode.Parse(body.ToString())!.AsObject();
            int applied = 0;
            if (doc["buffs"]?["add"] is JsonArray added)
                foreach (var buff in added.OfType<JsonObject>())
                {
                    buffs[Guid.Parse((string)buff["guid"]!)] = buff;
                    applied++;
                }
            return Copy(JsonSerializer.Serialize(new { applied, errors = Array.Empty<string>() }), dst, cap, size);
        }
        catch (Exception e) { Console.WriteLine(e); return 1; }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Find(uint kind, NativeStr key, ContentNative.Entry* entry) => ContentNative.NotFound;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static uint Revert(ulong owner) { buffs.Clear(); return 0; }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static uint Undefine(ulong owner) { items.Clear(); recipes.Clear(); return 0; }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Label(ulong owner, NativeStr label) => 0;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int NoStockProgram(SyncPrograms.Key* key, void** p, nuint* size) => 2;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Put(ulong owner, SyncPrograms.Key* key, void* p, nuint size, uint flags)
    {
        var id = new Guid(new ReadOnlySpan<byte>(key->Guid, 16));
        programs[id] = new ReadOnlySpan<byte>(p, (int)size).ToArray();
        Console.WriteLine($"PROGRAM {id} {size}");
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static void Release(ulong owner) => programs.Clear();
}
