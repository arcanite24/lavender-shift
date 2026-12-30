using System.Text.Json;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;

namespace LavenderShift.Launcher.Desktop;

// Custom radio stations: tools/lavender.py radio --json.
public partial class MainWindow
{
    private async Task<JsonElement> RunRadioAsync(IEnumerable<string> arguments)
    {
        if (_installation is null) throw new InvalidOperationException("The installation is not ready.");
        var result = await _installation.RunJsonAsync(new[] { "radio" }.Concat(arguments).Concat(StateArguments()),
            onLine: AppendLog);
        if (!result.Succeeded) throw new InvalidOperationException(result.Error("Radio management"));
        return result.Json!.Value;
    }

    private async Task ChangeRadioAsync(string[] arguments, string working, string? success)
    {
        SetBusy(true);
        RadioControls.IsEnabled = false;
        RadioList.IsEnabled = false;
        RadioStatusText.Text = working;
        string? message = success;
        try
        {
            if (arguments.Length > 0) await RunRadioAsync(arguments);
        }
        catch (Exception error)
        {
            message = error.Message;
        }
        try
        {
            ShowRadio(await RunRadioAsync(["list"]), message);
        }
        catch (Exception error)
        {
            RadioStatusText.Text = message ?? error.Message;
        }
        RadioControls.IsEnabled = true;
        RadioList.IsEnabled = true;
        SetBusy(false);
    }

    private void ShowRadio(JsonElement status, string? message)
    {
        RadioList.Children.Clear();
        var stations = status.TryGetProperty("stations", out var arr) && arr.ValueKind == JsonValueKind.Array
            ? arr.EnumerateArray().ToList() : [];
        foreach (var station in stations) RadioList.Children.Add(RadioRow(station));
        var ffmpeg = status.TryGetProperty("ffmpeg", out var ff) && ff.ValueKind == JsonValueKind.String;
        RadioNewButton.IsEnabled = status.TryGetProperty("free_slots", out var free) && free.GetArrayLength() > 0;
        RadioFfmpegButton.IsVisible = !ffmpeg;
        var outOfDate = status.TryGetProperty("out_of_date", out var ood) && ood.ValueKind == JsonValueKind.True;
        RadioStatusText.Text = message ?? (stations.Count == 0
            ? "No custom stations yet."
            : !ffmpeg
                ? "Building stations needs FFmpeg to encode the music. Install it from your package manager or locate the ffmpeg program."
                : outOfDate
                    ? "Changes are not built yet. Choose Build stations."
                    : "Built and ready. Stations apply at the next start.");
    }

    private Control RadioRow(JsonElement station)
    {
        var slot = station.GetProperty("slot").GetString()!;
        var name = station.GetProperty("name").GetString()!;
        var replaces = station.TryGetProperty("replaces", out var rep) ? rep.GetString() : slot;
        var tracks = station.TryGetProperty("tracks", out var tr) ? tr.GetInt32() : 0;
        var missing = station.TryGetProperty("missing", out var ms) && ms.ValueKind == JsonValueKind.Array ? ms.GetArrayLength() : 0;
        var hasLogo = station.TryGetProperty("logo", out var lg) && lg.ValueKind == JsonValueKind.String;
        var sources = station.TryGetProperty("sources", out var src) && src.ValueKind == JsonValueKind.Array
            ? src.EnumerateArray().Select(s => s.GetString()!).ToArray() : [];
        var nameBox = new TextBox { Text = name, MaxLength = 40, Width = 280, HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Left };
        async Task Rename()
        {
            var text = nameBox.Text?.Trim() ?? "";
            if (text.Length == 0 || text == name) { nameBox.Text = name; return; }
            await ChangeRadioAsync(["rename", slot, text], "Updating…", $"Renamed to {text}.");
        }
        nameBox.LostFocus += async (_, _) => await Rename();
        nameBox.KeyDown += (_, e) =>
        {
            if (e.Key == Key.Enter) Focus();
            else if (e.Key == Key.Escape) { nameBox.Text = name; Focus(); }
        };
        var keep = new CheckBox
        {
            IsChecked = station.TryGetProperty("mode", out var md) && md.GetString() == "add",
            Content = new TextBlock { Text = "Keep the station's own songs too", FontSize = 12 },
        };
        keep.IsCheckedChanged += async (_, _) => await ChangeRadioAsync(
            ["mode", slot, keep.IsChecked == true ? "add" : "replace"], "Updating…",
            keep.IsChecked == true ? "Your songs join the station's own." : "Only your songs play on this station.");
        Button Action(string text, Func<Task> run)
        {
            var button = new Button { Content = text, Margin = new Avalonia.Thickness(0, 0, 8, 6) };
            button.Classes.Add("quiet");
            button.Click += async (_, _) => await run();
            return button;
        }
        var actions = new WrapPanel();
        actions.Children.Add(Action("Add folder", async () =>
        {
            var folders = await StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions
                { Title = $"Choose music folders for {name}", AllowMultiple = true });
            var paths = folders.Select(folder => folder.TryGetLocalPath()).OfType<string>().ToArray();
            if (paths.Length > 0)
                await ChangeRadioAsync(new[] { "add", slot }.Concat(paths).ToArray(), "Updating…", "Music added.");
        }));
        actions.Children.Add(Action("Add songs", async () =>
        {
            var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = $"Choose songs for {name}", AllowMultiple = true,
                FileTypeFilter =
                [
                    new FilePickerFileType("Music") { Patterns = ["*.mp3", "*.wav", "*.flac", "*.ogg", "*.m4a", "*.aac", "*.opus", "*.wma"] },
                    FilePickerFileTypes.All,
                ],
            });
            var paths = files.Select(file => file.TryGetLocalPath()).OfType<string>().ToArray();
            if (paths.Length > 0)
                await ChangeRadioAsync(new[] { "add", slot }.Concat(paths).ToArray(), "Updating…", "Songs added.");
        }));
        if (sources.Length > 0)
            actions.Children.Add(Action("Clear music", () => ChangeRadioAsync(
                new[] { "remove", slot }.Concat(sources).ToArray(), "Updating…",
                "Music cleared. Your files were not touched.")));
        actions.Children.Add(Action(hasLogo ? "Change logo" : "Logo", async () =>
        {
            var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = $"Choose a PNG logo for {name}",
                FileTypeFilter = [new FilePickerFileType("PNG images") { Patterns = ["*.png"] }],
            });
            var path = files.Select(file => file.TryGetLocalPath()).OfType<string>().FirstOrDefault();
            if (path is not null)
                await ChangeRadioAsync(["logo", slot, path], "Updating…", "Logo set.");
        }));
        if (hasLogo)
            actions.Children.Add(Action("Own logo", () => ChangeRadioAsync(
                ["logo", slot, "--clear"], "Updating…", "The station's own logo is back.")));
        actions.Children.Add(Action("Delete", async () =>
        {
            if (await Dialog.AskAsync(this, "Delete station",
                    $"Delete {name}? {replaces} plays as on the disc again after you build stations. Your music files are not touched.",
                    "Delete", "Cancel") == "Delete")
                await ChangeRadioAsync(["delete", slot], "Updating…",
                    "Station deleted; your music files were not touched. Build stations to apply.");
        }));
        var details = $"Instead of {replaces} · {tracks} {(tracks == 1 ? "song" : "songs")}"
            + (missing > 0 ? $" · {missing} missing" : "") + (hasLogo ? " · own logo" : "");
        var row = new StackPanel { Spacing = 4 };
        row.Children.Add(nameBox);
        row.Children.Add(new TextBlock
        {
            Text = details, FontSize = 12, TextWrapping = Avalonia.Media.TextWrapping.Wrap,
            Foreground = Brush("MutedBrush"),
        });
        row.Children.Add(keep);
        row.Children.Add(actions);
        return row;
    }

    private async void RadioNew_Click(object? sender, RoutedEventArgs e) =>
        await ChangeRadioAsync(["create", "My Station"], "Updating…",
            "Station added. Rename it, add a music folder or songs, then build stations.");

    private async void RadioBuild_Click(object? sender, RoutedEventArgs e) =>
        await ChangeRadioAsync(["build"],
            "Encoding your music and building the stations…",
            "Stations built. They play from the next start.");

    private async void RadioFfmpeg_Click(object? sender, RoutedEventArgs e)
    {
        var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions { Title = "Choose the ffmpeg program" });
        var path = files.Select(file => file.TryGetLocalPath()).OfType<string>().FirstOrDefault();
        if (path is not null)
            await ChangeRadioAsync(["ffmpeg", path], "Updating…", "FFmpeg found. Build stations when ready.");
    }
}
