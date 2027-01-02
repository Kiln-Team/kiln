// SPDX-License-Identifier: MIT
// Client.OpenFolderDialog (docs/kiln/client.md "Opening a folder"): the system's own folder picker for mod UIs, the way
// Client.OpenUrl opens the browser: only while the game window has the focus, one dialog at a time, a refusal a result
// and a warn-once log line that never quotes the path. The game process is always a Windows PE (under Proton that is
// Wine), so one Win32 COM backend covers every platform: IFileOpenDialog with FOS_PICKFOLDERS (and
// FOS_FORCEFILESYSTEM), owned by the game window (the foreground-window owner Client.Clipboard uses), shown on a
// dedicated STA thread that blocks in Show the way UrlOpener.ShellOpen blocks in ShellExecuteW. There is no Kiln
// pre-dialog: the player operates the picker itself. Under Proton the path is already a Windows one (a mod passes what
// the OS gives): no Z:\ translation happens here.
// Capability client.open_folder_dialog: a game client whose system can show the picker.
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>How <see cref="Client.OpenFolderDialog"/> ended. Since 1.1.0.</summary>
public enum FolderPickOutcome
{
    /// <summary>The player chose a folder; its path is in <see cref="FolderPickResult.Path"/>.</summary>
    Picked,
    /// <summary>The player closed the picker without choosing (Cancel, Escape, the window's close).</summary>
    Cancelled,
    /// <summary>No picker: a path that breaks the rules, the game has no focus, or a picker is already open (a
    /// warn-once log line says why, never the path).</summary>
    Refused,
    /// <summary>No picker: not a game client (a dedicated server), or the system refused to show one.</summary>
    Unavailable,
}

/// <summary>The answer of <see cref="Client.OpenFolderDialog"/>: the outcome and, when
/// <see cref="FolderPickOutcome.Picked"/>, the folder's absolute Windows path (else null). Since 1.1.0.</summary>
/// <param name="Outcome">How the call ended.</param>
/// <param name="Path">The picked folder's path when <paramref name="Outcome"/> is <see
/// cref="FolderPickOutcome.Picked"/>, else null. Under Proton this is the Windows path the picker shows (a <c>Z:\</c>
/// drive letter and all); Kiln never translates it.</param>
public readonly record struct FolderPickResult(FolderPickOutcome Outcome, string? Path);

public static unsafe partial class Client
{
    /// <summary>The capability row of <see cref="OpenFolderDialog"/>.</summary>
    internal const string OpenFolderDialogCapability = "client.open_folder_dialog";

    /// <summary>Opens the system's own folder picker (Windows: <c>IFileOpenDialog</c> with <c>FOS_PICKFOLDERS</c>; under
    /// Proton that is Wine's, the same picker Explorer's would show) and returns the folder the player chose.
    /// <paramref name="initialPath"/> is where the picker opens: a Windows drive path (<c>C:\...</c> or
    /// <c>C:/...</c> — forward slashes become backslashes before the path reaches the shell) or a share
    /// (<c>\\server\share</c> or <c>//server/share</c>), at most <see cref="FolderPicker.MaxLength"/> characters, no
    /// control characters; a single leading slash is not a folder (it would mean the root of whatever drive is
    /// current) and is refused. null or empty opens the picker at its own place, and a path the shell cannot make an
    /// item of is that place too. Under Proton the path is already a Windows one: Kiln never translates it (no <c>Z:\</c>
    /// rewriting). Refused while the game has no focus, and a second call while one picker is open is refused too.
    /// Game client only; any thread (the picker runs on a dedicated STA thread; the task completes when the player
    /// answers). Since 1.1.0.</summary>
    /// <returns><see cref="FolderPickOutcome.Picked"/> with the folder's path; <see cref="FolderPickOutcome.Cancelled"/>;
    /// <see cref="FolderPickOutcome.Refused"/> (a bad path, no focus or one already open: a warn-once log line says why,
    /// never the path); <see cref="FolderPickOutcome.Unavailable"/> (a dedicated server, or the system refused).</returns>
    [ClientOnly, AnyThread]
    public static Task<FolderPickResult> OpenFolderDialog(string? initialPath) => FolderPicker.Open(initialPath);
}

/// <summary>Client.OpenFolderDialog's steps, with seams for tests: the side, the focus, the picker.</summary>
internal static class FolderPicker
{
    /// <summary>The most characters an <c>initialPath</c> may have: the same cap as a link's (UrlRules.MaxLength),
    /// so a path and a URL a mod holds are capped alike.</summary>
    internal const int MaxLength = UrlRules.MaxLength;

    internal static Func<bool> IsGameClient = static () =>
    {
        try { return Client.Available && Client.IsClient; }
        catch (Exception e) when (e is InvalidOperationException or TypeLoadException) { return false; }
    };
    internal static Func<bool> HasFocus = UrlOpener.GameHasFocus;

    /// <summary>The picker itself: (initialPath) to the answer. The system dialog by default
    /// (<see cref="ShowWithSystemDialog"/>, as UrlOpener's Launch is ShellOpen — the real implementation lives in this
    /// assembly); tests fake this, and an explicit null (a fake's "no picker") answers Unavailable.</summary>
    internal static Func<string?, Task<FolderPickResult>>? Show = ShowWithSystemDialog;

    /// <summary>The production warn sink, named so <see cref="ResetForTests"/> can put it back —
    /// a test's fake left on the seam would swallow every later refusal's log line.</summary>
    private static readonly Action<string> WarnDefault = static text =>
    {
        try { Backend.Current.Log(0, LogLevel.Warn, text); }
        catch (Exception) { }
    };

    internal static Action<string> Warn = WarnDefault;

    private static readonly HashSet<string> Warned = new(StringComparer.Ordinal);
    private static int _showing;  // Interlocked: one picker at a time (the OS picker is modal to the game)

    private static void WarnOnce(string reason)
    {
        lock (Warned)
            if (!Warned.Add(reason)) return;
        Warn($"Client.OpenFolderDialog: a folder pick was refused: {reason} (the path itself is not logged)");
    }

    internal static void ResetForTests()
    {
        lock (Warned) Warned.Clear();
        _showing = 0;
        IsGameClient = static () =>
        {
            try { return Client.Available && Client.IsClient; }
            catch (Exception e) when (e is InvalidOperationException or TypeLoadException) { return false; }
        };
        HasFocus = UrlOpener.GameHasFocus;
        Show = ShowWithSystemDialog;
        Warn = WarnDefault;
    }

    public static async Task<FolderPickResult> Open(string? initialPath)
    {
        if (FolderRules.Problem(initialPath) is { } problem)
        {
            WarnOnce(problem);
            return new FolderPickResult(FolderPickOutcome.Refused, null);
        }
        // The shell takes backslashes only: a forward-slashed C:/... would silently open the picker somewhere
        // else, so the path is normalized before it goes anywhere near one (#542, James).
        initialPath = FolderRules.ShellPath(initialPath);
        if (!IsGameClient()) return new FolderPickResult(FolderPickOutcome.Unavailable, null);
        if (!HasFocus())
        {
            WarnOnce("the game window does not have the focus");
            return new FolderPickResult(FolderPickOutcome.Refused, null);
        }
        if (Show is not { } show) return new FolderPickResult(FolderPickOutcome.Unavailable, null);
        if (Interlocked.Exchange(ref _showing, 1) != 0)
        {
            WarnOnce("a folder dialog is already open");
            return new FolderPickResult(FolderPickOutcome.Refused, null);
        }
        try
        {
            try { return await show(initialPath).ConfigureAwait(false); }
            catch (Exception e) when (e is InvalidOperationException or ObjectDisposedException)
            {
                return new FolderPickResult(FolderPickOutcome.Unavailable, null);
            }
        }
        finally { Volatile.Write(ref _showing, 0); }
    }

    // ---- Windows (and Wine) ------------------------------------------------------------------------------------------

    /// <summary>The picker on a dedicated STA thread (Show blocks there until the player answers, and the COM dialog
    /// wants a single-threaded apartment), never the game's: the task completes when the thread is done.</summary>
    internal static Task<FolderPickResult> ShowWithSystemDialog(string? initialPath)
    {
        var done = new TaskCompletionSource<FolderPickResult>(TaskCreationOptions.RunContinuationsAsynchronously);
        if (!OperatingSystem.IsWindows())
        {
            done.TrySetResult(new FolderPickResult(FolderPickOutcome.Unavailable, null));
            return done.Task;
        }
        // The task must complete whatever PickOnSta does: an exception past the COM ones it
        // catches (practically only an out-of-memory) would otherwise hang the caller's task
        // and leave _showing set, refusing every later picker for the process.
        var t = new Thread(() =>
        {
            try { done.TrySetResult(PickOnSta(initialPath)); }
            catch (Exception) { done.TrySetResult(new FolderPickResult(FolderPickOutcome.Unavailable, null)); }
        }) { IsBackground = true, Name = "kiln-open-folder" };
        t.SetApartmentState(ApartmentState.STA);
        t.Start();
        return done.Task;
    }

    private static FolderPickResult PickOnSta(string? initialPath)
    {
        if (!OperatingSystem.IsWindows()) return new FolderPickResult(FolderPickOutcome.Unavailable, null);
        int hr;
        try { hr = CoInitializeEx(0, CoInitApartmentThreaded); }
        catch (Exception e) when (e is DllNotFoundException or EntryPointNotFoundException)
        {
            return new FolderPickResult(FolderPickOutcome.Unavailable, null);
        }
        if (hr is not (HrOk or HrFalse)) return new FolderPickResult(FolderPickOutcome.Unavailable, null);
        try { return ShowAndPick(initialPath); }
        finally
        {
            try { CoUninitialize(); }
            catch (Exception) { }
        }
    }

    private static FolderPickResult ShowAndPick(string? initialPath)
    {
        IFileOpenDialog? dialog = null;
        try
        {
            // one reference per out-parameter: the dialog is created straight as an IFileOpenDialog (no object cast,
            // no second QueryInterface reference to chase at release)
            if (CoCreateInstance(in ClsidFileOpenDialog, 0, ClsctxInprocServer, in IIDFileOpenDialog, out dialog) != HrOk || dialog is null)
                return new FolderPickResult(FolderPickOutcome.Unavailable, null);
            if (dialog.SetOptions(FosPickFolders | FosForceFileSystem) != HrOk)
                return new FolderPickResult(FolderPickOutcome.Unavailable, null);
            if (!string.IsNullOrEmpty(initialPath))
            {
                // open at the folder when the shell can make an item of it; a path it cannot is the picker's own place
                if (SHCreateItemFromParsingName(initialPath, 0, in IIDShellItem, out var folder) == HrOk && folder is not null)
                {
                    try { dialog.SetFolder(folder); }
                    finally { ReleaseCom(folder); }
                }
            }
            var shown = dialog.Show(GameWindow());
            if (shown == ErrorCancelled) return new FolderPickResult(FolderPickOutcome.Cancelled, null);
            if (shown != HrOk) return new FolderPickResult(FolderPickOutcome.Unavailable, null);
            if (dialog.GetResults(out var results) != HrOk || results is null)
                return new FolderPickResult(FolderPickOutcome.Unavailable, null);
            try
            {
                if (results.GetCount(out var count) != HrOk || count == 0)
                    return new FolderPickResult(FolderPickOutcome.Unavailable, null);
                if (results.GetItemAt(0, out var item) != HrOk || item is null)
                    return new FolderPickResult(FolderPickOutcome.Unavailable, null);
                try
                {
                    return item.GetDisplayName(SigdnFilesystemPath, out var path) == HrOk && path is not null
                        ? new FolderPickResult(FolderPickOutcome.Picked, path)
                        : new FolderPickResult(FolderPickOutcome.Unavailable, null);
                }
                finally { ReleaseCom(item); }
            }
            finally { ReleaseCom(results); }
        }
        catch (Exception e) when (e is COMException or DllNotFoundException or EntryPointNotFoundException)
        {
            return new FolderPickResult(FolderPickOutcome.Unavailable, null);
        }
        finally
        {
            ReleaseCom(dialog);
        }
    }

    /// <summary>Releases one COM object the picker made (the RCW holds the one reference each out-parameter
    /// returned; net10 dropped Marshal.Release(object), so ReleaseComObject is the release). Only ever reached on
    /// Windows (PickOnSta's guard), where COM interop lives.</summary>
    private static void ReleaseCom(object? com)
    {
        if (com is not null && OperatingSystem.IsWindows()) Marshal.ReleaseComObject(com);
    }

    /// <summary>The game window a dialog is owned by: the foreground window when this process owns it, else 0 (the
    /// picker then owns nothing, as UrlOpener.ShellOpen's does). The same owner check Client.Clipboard's uses.</summary>
    internal static nint GameWindow()
    {
        if (!OperatingSystem.IsWindows()) return 0;
        try
        {
            var w = GetForegroundWindow();
            if (w == 0) return 0;
            GetWindowThreadProcessId(w, out var pid);
            return pid == (uint)Environment.ProcessId ? w : 0;
        }
        catch (Exception e) when (e is DllNotFoundException or EntryPointNotFoundException) { return 0; }
    }

    // HRESULTs and COM constants of the picker (shobjidl: FOS_*, SIGDN_FILESYSPATH; winerror: ERROR_CANCELLED)
    private const int HrOk = 0;
    private const int HrFalse = 1;  // CoInitializeEx: already initialized this apartment the same way
    private const int ErrorCancelled = unchecked((int)0x800704C7);  // ERROR_CANCELLED: the player closed the picker
    private const uint CoInitApartmentThreaded = 2;  // COINIT_APARTMENTTHREADED
    private const uint ClsctxInprocServer = 1;  // CLSCTX_INPROC_SERVER
    private const uint FosPickFolders = 0x20;  // FOS_PICKFOLDERS: choose folders, not files
    private const uint FosForceFileSystem = 0x40;  // FOS_FORCEFILESYSTEM: no virtual folders (a Control Panel item is no folder)
    private const uint SigdnFilesystemPath = 0x80058000;  // SIGDN_FILESYSPATH: the item's "C:\..." path
    private static readonly Guid ClsidFileOpenDialog = new("DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7");
    private static readonly Guid IIDFileOpenDialog = new("d57c7288-d4ad-4768-be02-9d969532d960");
    private static readonly Guid IIDShellItem = new("43826D1E-E718-42EE-BC55-A1E261C37BFE");

    [DllImport("ole32")]
    private static extern int CoCreateInstance(in Guid clsid, nint outer, uint context, in Guid iid, [MarshalAs(UnmanagedType.Interface)] out IFileOpenDialog ppv);

    [DllImport("ole32")]
    private static extern int CoInitializeEx(nint reserved, uint coInit);

    [DllImport("ole32")]
    private static extern void CoUninitialize();

    [DllImport("shell32", CharSet = CharSet.Unicode)]
    private static extern int SHCreateItemFromParsingName(string path, nint bindCtx, in Guid riid, [MarshalAs(UnmanagedType.Interface)] out IShellItem item);

    [DllImport("user32")]
    private static extern nint GetForegroundWindow();

    [DllImport("user32")]
    private static extern uint GetWindowThreadProcessId(nint window, out uint pid);
}

/// <summary>The path rules of <see cref="Client.OpenFolderDialog"/>, as strict as UrlRules' for a link.</summary>
internal static class FolderRules
{
    /// <summary>Null when <paramref name="path"/> may open the picker, else why not (never quoting it).</summary>
    public static string? Problem(string? path)
    {
        if (string.IsNullOrEmpty(path)) return null;  // the picker opens at its own place
        if (path.Length > FolderPicker.MaxLength) return $"a path is at most {FolderPicker.MaxLength} characters";
        foreach (var c in path)
            if (c < ' ' || c == '\x7f' || char.IsControl(c)) return "a path has no control characters";
        if (!Rooted(path)) return "a path that is not a drive path or a share (C:\\... or \\\\server\\share)";
        return null;
    }

    /// <summary>A Windows drive path (<c>C:\...</c> or <c>C:/...</c>) or a share (<c>\\server\share</c> or
    /// <c>//server/share</c>). A single leading separator is not a folder — it means the root of whatever drive is
    /// current (#542, James) — so <c>/...</c> and <c>\...</c> are refused. Deliberately not
    /// <see cref="System.IO.Path.IsPathRooted(string?)"/>: the tests run on any OS and the path is always a Windows
    /// one (under Proton a mod passes what the OS gives; no Z:\ rewriting happens here).</summary>
    internal static bool Rooted(string path)
    {
        if (path.Length == 0) return false;
        // A share: two separators (\\server\share, //server/share); a single one is the current drive's root.
        if (path.Length >= 2 && (path[0] is '/' or '\\') && (path[1] is '/' or '\\')) return true;
        // A drive path: C:\... or C:/...
        return path.Length >= 3 && path[0] is >= 'A' and <= 'Z' or >= 'a' and <= 'z' && path[1] == ':' && path[2] is '/' or '\\';
    }

    /// <summary>The shell form of <paramref name="path"/>: <c>/</c> becomes <c>\</c> before the path goes to
    /// <c>SHCreateItemFromParsingName</c> — the shell does not take a forward-slashed drive path (<c>C:/...</c>) and
    /// would silently open the picker somewhere else (#542, James).</summary>
    internal static string? ShellPath(string? path) => path?.Replace('/', '\\');
}

// The COM interfaces of the picker, laid out as shobjidl.h has them (the same order the .NET Framework's own
// interop uses). Only Show, SetOptions, SetFolder, GetResults, GetCount, GetItemAt and GetDisplayName are called;
// the rest keeps the vtable slots right. All PreserveSig: a failure is an HRESULT to check, never an exception.

[ComImport, Guid("d57c7288-d4ad-4768-be02-9d969532d960"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IFileOpenDialog
{
    [PreserveSig] int Show(nint hwndParent);  // IModalWindow
    [PreserveSig] int SetFileTypes(uint cFileTypes, nint rgFilterSpec);
    [PreserveSig] int SetFileTypeIndex(uint iFileType);
    [PreserveSig] int GetFileTypeIndex(out uint piFileType);
    [PreserveSig] int Advise(nint pfde, out uint pdwCookie);
    [PreserveSig] int Unadvise(uint dwCookie);
    [PreserveSig] int SetOptions(uint dwOptions);
    [PreserveSig] int GetOptions(out uint pdwOptions);
    [PreserveSig] int SetDefaultFolder(IShellItem psi);
    [PreserveSig] int SetFolder(IShellItem psi);
    [PreserveSig] int GetFolder(out IShellItem ppsi);
    [PreserveSig] int GetCurrentSelection(out IShellItem ppsi);
    [PreserveSig] int SetFileName([MarshalAs(UnmanagedType.LPWStr)] string pszName);
    [PreserveSig] int GetFileName([MarshalAs(UnmanagedType.LPWStr)] out string pszName);
    [PreserveSig] int SetTitle([MarshalAs(UnmanagedType.LPWStr)] string pszTitle);
    [PreserveSig] int SetOkButtonLabel([MarshalAs(UnmanagedType.LPWStr)] string pszText);
    [PreserveSig] int SetFileNameLabel([MarshalAs(UnmanagedType.LPWStr)] string pszLabel);
    [PreserveSig] int GetResult(out IShellItem ppsi);
    [PreserveSig] int AddPlace(IShellItem psi, int alignment);
    [PreserveSig] int SetDefaultExtension([MarshalAs(UnmanagedType.LPWStr)] string pszDefaultExtension);
    [PreserveSig] int Close(int hr);
    [PreserveSig] int SetClientGuid(ref Guid guid);
    [PreserveSig] int ClearClientData();
    [PreserveSig] int SetFilter(nint pFilter);
    [PreserveSig] int GetResults(out IShellItemArray ppenum);
    [PreserveSig] int GetSelectedItems(out IShellItemArray ppsai);
}

[ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IShellItem
{
    [PreserveSig] int BindToHandler(nint pbc, ref Guid bhid, ref Guid riid, out IntPtr ppv);
    [PreserveSig] int GetParent(out IShellItem ppsi);
    [PreserveSig] int GetDisplayName(uint sigdnName, [MarshalAs(UnmanagedType.LPWStr)] out string ppszName);
    [PreserveSig] int GetAttributes(uint sfgaoMask, out uint psfgaoAttribs);
    [PreserveSig] int Compare(IShellItem psi, uint hint, out int piOrder);
}

[ComImport, Guid("B63EA76D-1F85-456F-A19C-48159EFA858B"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IShellItemArray
{
    [PreserveSig] int BindToHandler(nint pbc, ref Guid rbhid, ref Guid riid, out IntPtr ppvOut);
    [PreserveSig] int GetPropertyStore(int flags, ref Guid riid, out IntPtr ppv);
    [PreserveSig] int GetPropertyDescriptionList(nint keyType, ref Guid riid, out IntPtr ppv);  // PROPERTYKEY by value; never called
    [PreserveSig] int GetAttributes(uint dwAttribFlags, uint sfgaoMask, out uint psfgaoAttribs);
    [PreserveSig] int GetCount(out uint pdwNumItems);
    [PreserveSig] int GetItemAt(uint dwIndex, out IShellItem ppsi);
    [PreserveSig] int EnumItems(out IntPtr ppenumShellItems);
}