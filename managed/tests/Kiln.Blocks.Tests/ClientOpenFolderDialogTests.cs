// SPDX-License-Identifier: MIT
// Client.OpenFolderDialog (Kiln.Client Client.OpenFolderDialog.cs, 1.1.0) without a game: the path rules (a drive
// path or a share, or null/empty for the picker's own place; 2048 characters, no control characters, a single leading
// slash refused, forward slashes turned into backslashes), and the steps on fakes: refused before any picker, no
// picker without a game client or without the focus, the picked path rides along, Cancelled passes through, one
// picker at a time, and a refusal's log line never quoting the path. The Win32 picker itself (IFileOpenDialog on its
// STA thread) needs a game; these are its seams.
using Xunit;

namespace Kiln.BlockTests;

[Collection("ui blocks")]
public sealed class ClientOpenFolderDialogTests : IDisposable
{
    private readonly List<string> _warnings = [];
    private readonly List<string?> _asked = [];
    private FolderPickOutcome _outcome = FolderPickOutcome.Picked;
    private string? _picked = @"C:\Mods\picturecraft";
    private bool _focus = true, _client = true;

    public ClientOpenFolderDialogTests()
    {
        FolderPicker.ResetForTests();
        FolderPicker.Warn = _warnings.Add;
        FolderPicker.Show = path =>
        {
            _asked.Add(path);
            return Task.FromResult(_outcome == FolderPickOutcome.Picked
                ? new FolderPickResult(FolderPickOutcome.Picked, _picked)
                : new FolderPickResult(_outcome, null));
        };
        FolderPicker.HasFocus = () => _focus;
        FolderPicker.IsGameClient = () => _client;
    }

    public void Dispose()
    {
        FolderPicker.Show = null;
        FolderPicker.ResetForTests();
    }

    [Theory]
    [InlineData(null)]  // the picker opens at its own place
    [InlineData("")]
    [InlineData(@"C:\Mods")]
    [InlineData(@"D:\My Mods\picturecraft")]  // spaces are a folder's business, not a command line's
    [InlineData(@"C:/Mods/picturecraft")]  // forward slashes: normalized before the shell sees them (#542)
    [InlineData(@"\\server\share\mods")]
    [InlineData(@"//server/share/mods")]
    [InlineData(@"C:\日本語\mod")]
    public void Allowed_paths(string? path) => Assert.Null(FolderRules.Problem(path));

    [Theory]
    [InlineData("Mods\\relative")]
    [InlineData(@"C:Mods")]  // drive-relative: not a root
    [InlineData("relative\\path")]
    [InlineData("/")]  // a single leading slash: the root of whatever drive is current, not a folder (#542)
    [InlineData(@"\")]
    [InlineData("/home/player/.config")]  // looks like a Linux path; the shell would read it as \home\...
    [InlineData("C:\0mods")]
    [InlineData("C:\\mods\n\tamed")]
    [InlineData("C:\\mods\u007f")]
    [InlineData("C:\\mods\u0085")]
    public void Refused_paths(string path) => Assert.NotNull(FolderRules.Problem(path));

    [Fact]
    public void A_path_is_at_most_2048_characters()
    {
        var head = @"C:\";
        Assert.Null(FolderRules.Problem(head + new string('a', FolderPicker.MaxLength - head.Length)));
        Assert.NotNull(FolderRules.Problem(head + new string('a', FolderPicker.MaxLength - head.Length + 1)));
    }

    [Theory]
    [InlineData(@"C:\Mods", true)]
    [InlineData(@"C:/Mods", true)]
    [InlineData(@"c:\mods", true)]
    [InlineData(@"\\server\share", true)]
    [InlineData(@"//server/share", true)]
    [InlineData(@"/", false)]  // a single leading slash: the current drive's root, not a folder (#542)
    [InlineData(@"\", false)]
    [InlineData(@"/mods", false)]
    [InlineData(@"C:Mods", false)]
    [InlineData("Mods", false)]
    [InlineData("", false)]
    public void Rooted_is_a_drive_path_or_a_share_on_any_OS(string path, bool rooted) => Assert.Equal(rooted, FolderRules.Rooted(path));

    [Fact]
    public void Forward_slashes_become_backslashes_in_the_shell_form()
    {
        // #542: the shell does not take C:/... and would silently open the picker somewhere else
        Assert.Equal(@"C:\Mods", FolderRules.ShellPath(@"C:/Mods"));
        Assert.Equal(@"\\server\share", FolderRules.ShellPath(@"//server/share"));
        Assert.Equal(@"C:\Mods", FolderRules.ShellPath(@"C:\Mods"));  // already the shell form
        Assert.Null(FolderRules.ShellPath(null));
    }

    [Fact]
    public async Task The_picker_gets_the_backslash_form_of_a_forward_slashed_path()
    {
        await Client.OpenFolderDialog(@"C:/Mods");
        Assert.Equal([@"C:\Mods"], _asked);  // normalized before the picker (and the shell) see it (#542)
        Assert.Empty(_warnings);
    }

    [Fact]
    public async Task Picked_rides_the_paths_along_and_the_picker_gets_the_initial_path()
    {
        var result = await Client.OpenFolderDialog(@"C:\Mods");
        Assert.Equal(new FolderPickResult(FolderPickOutcome.Picked, @"C:\Mods\picturecraft"), result);
        Assert.Equal([@"C:\Mods"], _asked);
        await Client.OpenFolderDialog(null);  // null: the picker's own place, passed on as null
        Assert.Equal([@"C:\Mods", null], _asked);
        Assert.Empty(_warnings);
    }

    [Fact]
    public async Task Cancelled_passes_through_with_no_path()
    {
        _outcome = FolderPickOutcome.Cancelled;
        var result = await Client.OpenFolderDialog(@"C:\Mods");
        Assert.Equal(new FolderPickResult(FolderPickOutcome.Cancelled, null), result);
        Assert.Empty(_warnings);
    }

    [Fact]
    public async Task A_bad_path_is_refused_before_any_picker_with_one_warning_that_never_quotes_it()
    {
        Assert.Equal(FolderPickOutcome.Refused, (await Client.OpenFolderDialog("no\\root")).Outcome);
        Assert.Equal(FolderPickOutcome.Refused, (await Client.OpenFolderDialog("no\\root")).Outcome);
        Assert.Empty(_asked);
        var w = Assert.Single(_warnings);  // once per reason
        Assert.DoesNotContain("no\\root", w);
    }

    [Fact]
    public async Task No_focus_refuses_and_no_client_or_no_picker_is_unavailable()
    {
        _focus = false;
        Assert.Equal(FolderPickOutcome.Refused, (await Client.OpenFolderDialog(@"C:\Mods")).Outcome);
        Assert.Empty(_asked);
        _focus = true;
        _client = false;
        Assert.Equal(FolderPickOutcome.Unavailable, (await Client.OpenFolderDialog(@"C:\Mods")).Outcome);
        _client = true;
        FolderPicker.Show = null;
        Assert.Equal(FolderPickOutcome.Unavailable, (await Client.OpenFolderDialog(@"C:\Mods")).Outcome);
        Assert.Empty(_asked);
    }

    [Fact]
    public async Task One_picker_at_a_time_and_a_second_call_is_refused_until_the_first_answers()
    {
        var gate = new TaskCompletionSource<FolderPickResult>(TaskCreationOptions.RunContinuationsAsynchronously);
        FolderPicker.Show = _ => { _asked.Add(null); return gate.Task; };
        var first = Client.OpenFolderDialog(@"C:\Mods");
        Assert.Equal(FolderPickOutcome.Refused, (await Client.OpenFolderDialog(@"C:\Other")).Outcome);  // while the first is open
        gate.TrySetResult(new FolderPickResult(FolderPickOutcome.Picked, @"C:\Mods"));
        Assert.Equal(FolderPickOutcome.Picked, (await first).Outcome);
        Assert.Equal([null], _asked);  // the refused call never reached the picker
        _outcome = FolderPickOutcome.Picked;
        Assert.Equal(FolderPickOutcome.Picked, (await Client.OpenFolderDialog(@"C:\Mods")).Outcome);  // and the next one opens
        Assert.Equal([null, null], _asked);
    }
}