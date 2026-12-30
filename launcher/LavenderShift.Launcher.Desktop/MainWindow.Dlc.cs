using System.Text.Json;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Platform.Storage;
using LavenderShift.Launcher.Setup;

namespace LavenderShift.Launcher.Desktop;

// FH2 DLC management (lavender.py dlc) and Title Update v2 re-import.
public partial class MainWindow
{
    private async Task LoadDlcPanelAsync()
    {
        await ChangeDlcAsync(null, null, "Changes apply the next time you start the game.");
        RefreshTitleUpdateStatus();
    }

    private void RefreshTitleUpdateStatus()
    {
        if (_installation is null) return;
        var st = _installation.Status();
        TitleUpdateStatusText.Text = st.TitleUpdateReady
            ? $"Title Update v2 verified in {st.TitleUpdateRoot}."
            : "Title Update v2 is missing. Import your TU2 package, ZIP or folder.";
    }

    private async Task ChangeDlcAsync(string[]? action, string? working, string success)
    {
        if (_installation is null) return;
        if (!_installation.HasPythonBackend)
        {
            DlcSummaryText.Text = "DLC helper (tools/lavender.py) is not bundled here.";
            DlcStatusText.Text = "";
            return;
        }
        SetBusy(true);
        DlcControls.IsEnabled = false;
        DlcList.IsEnabled = false;
        DlcStatusText.Text = working ?? "Reading content…";
        string message = success;
        if (action is not null)
        {
            var change = await _installation.RunJsonAsync(new[] { "dlc" }.Concat(action).Concat(StateArguments()),
                onLine: AppendLog);
            if (!change.Succeeded)
            {
                message = change.Error("DLC management");
                AppendLog($"DLC: {message}");
            }
        }
        var status = await _installation.RunJsonAsync(new[] { "dlc", "status" }.Concat(StateArguments()));
        if (status.Succeeded) ShowDlc(status.Json!.Value);
        else message = action is null ? status.Error("DLC management") : message;
        DlcStatusText.Text = message;
        DlcControls.IsEnabled = true;
        DlcList.IsEnabled = true;
        SetBusy(false);
    }

    private void ShowDlc(JsonElement status)
    {
        DlcList.Children.Clear();
        var packages = status.TryGetProperty("packages", out var arr) && arr.ValueKind == JsonValueKind.Array
            ? arr.EnumerateArray().ToList() : [];
        foreach (var package in packages)
        {
            var id = package.TryGetProperty("package_id", out var pid) ? pid.GetString() ?? "" : "";
            var name = package.TryGetProperty("display_name", out var dn) ? dn.GetString() ?? id : id;
            DlcList.Children.Add(DlcRow(id, name, package));
        }
        var enabled = packages.Count(p => p.TryGetProperty("enabled", out var on) && on.ValueKind == JsonValueKind.True);
        DlcSummaryText.Text = packages.Count == 0
            ? "No DLC imported for this installation."
            : $"{packages.Count} imported · {enabled} enabled";
    }

    private Control DlcRow(string id, string name, JsonElement package)
    {
        var enabled = package.TryGetProperty("enabled", out var on) && on.ValueKind == JsonValueKind.True;
        var status = package.TryGetProperty("status", out var value) ? value.GetString() ?? "" : "";
        var row = new DockPanel();
        var toggle = new Button
        {
            Content = enabled ? "Disable" : "Enable", MinWidth = 88,
            VerticalAlignment = VerticalAlignment.Center, HorizontalContentAlignment = HorizontalAlignment.Center,
        };
        toggle.Classes.Add("quiet");
        toggle.Padding = new Avalonia.Thickness(16, 8);
        Avalonia.Automation.AutomationProperties.SetName(toggle, $"{(enabled ? "Disable" : "Enable")} {name}");
        toggle.Click += async (_, _) =>
        {
            if (_busy) return;
            await ChangeDlcAsync([enabled ? "disable" : "enable", id], "Updating…",
                "Updated. Applies at the next start; saves were not changed.");
        };
        DockPanel.SetDock(toggle, Dock.Right);
        row.Children.Add(toggle);

        var label = new StackPanel { Margin = new Avalonia.Thickness(0, 0, 18, 0), VerticalAlignment = VerticalAlignment.Center };
        label.Children.Add(new TextBlock { Text = name, FontSize = 14, TextWrapping = Avalonia.Media.TextWrapping.Wrap });
        label.Children.Add(new TextBlock
        {
            Text = string.IsNullOrEmpty(status) ? (enabled ? "Enabled" : "Disabled") : $"{(enabled ? "Enabled" : "Disabled")} · {status}",
            FontSize = 12, Margin = new Avalonia.Thickness(0, 2, 0, 0),
            Foreground = Brush("MutedBrush"),
        });
        row.Children.Add(label);
        return row;
    }

    private async Task ImportDlcAsync(IReadOnlyList<string> paths)
    {
        if (paths.Count == 0) return;
        await ChangeDlcAsync(new[] { "import" }.Concat(paths).ToArray(),
            $"Importing {paths.Count} item{(paths.Count == 1 ? "" : "s")}…",
            "Imported. Enable any pack to use it on the next start.");
    }

    private async void ImportDlc_Click(object? sender, RoutedEventArgs e)
    {
        if (_busy) return;
        var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
        {
            Title = "Choose FH2 DLC packages or ZIPs", AllowMultiple = true,
            FileTypeFilter = [FilePickerFileTypes.All],
        });
        var paths = files.Select(f => f.TryGetLocalPath()).OfType<string>().ToList();
        if (paths.Count > 0) await ImportDlcAsync(paths);
    }

    private async void ImportDlcFolder_Click(object? sender, RoutedEventArgs e)
    {
        if (_busy) return;
        var folders = await StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions
            { Title = "Choose a folder of FH2 DLC packages", AllowMultiple = false });
        var paths = folders.Select(f => f.TryGetLocalPath()).OfType<string>().ToList();
        if (paths.Count > 0) await ImportDlcAsync(paths);
    }

    private async void ImportTitleUpdate_Click(object? sender, RoutedEventArgs e)
    {
        if (_busy || _installation is null) return;
        var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
        {
            Title = "Choose FH2 Title Update v2 package or ZIP", AllowMultiple = false,
            FileTypeFilter = [FilePickerFileTypes.All],
        });
        if (files.Count > 0 && files[0].TryGetLocalPath() is { } path) await ReimportTitleUpdateAsync(path);
    }

    private async void ImportTitleUpdateFolder_Click(object? sender, RoutedEventArgs e)
    {
        if (_busy || _installation is null) return;
        var folders = await StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions
            { Title = "Choose folder containing FH2 Title Update v2", AllowMultiple = false });
        if (folders.Count > 0 && folders[0].TryGetLocalPath() is { } path) await ReimportTitleUpdateAsync(path);
    }

    private async Task ReimportTitleUpdateAsync(string source)
    {
        if (_installation is null) return;
        SetBusy(true);
        TitleUpdateStatusText.Text = "Verifying and importing Title Update v2…";
        try
        {
            var tuRoot = _installation.TitleUpdateRoot;
            if (Directory.Exists(tuRoot)) Directory.Delete(tuRoot, recursive: true);
            await GameInstaller.InstallAsync(null, source, _installation.StateRoot, null, CancellationToken.None);
            RefreshTitleUpdateStatus();
        }
        catch (Exception error)
        {
            TitleUpdateStatusText.Text = "Title Update v2 import failed: " + error.Message;
            AppendLog($"TU2: {error.Message}");
        }
        finally
        {
            SetBusy(false);
        }
    }
}
