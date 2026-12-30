using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Imaging;
using LavenderShift.Launcher.Mods;
using Microsoft.Win32;

namespace LavenderShift.Launcher;

// The mod manager: Mods on the main screen lists <user>/mods with what each
// mod.toml says about the mod, switches them in enabled_mods, and installs
// and removes them via tools/lavender.py mods --json.
public partial class MainWindow
{
    private bool modsOpen;
    private bool modsBusy;
    private ModsStatus? _mods;
    private int _modImage;
    private string _modsSaveChange = "";
    private bool _modFactsShown;

    private ModEntry? SelectedMod => ModsList.SelectedItem as ModEntry;

    private async void ModsButton_Click(object sender, RoutedEventArgs e)
    {
        if (modsBusy || layout is null || mode is not (Mode.Ready or Mode.Playing)) return;
        StopAndroidShare();
        androidOpen = false;
        modsOpen = true;
        _modFactsShown = false;
        ShowModFacts();
        HideFailure();
        SetMode(mode);
        await ChangeModsAsync("list");
    }

    private void CloseModsButton_Click(object sender, RoutedEventArgs e)
    {
        if (modsBusy) return;
        modsOpen = false;
        SetMode(mode);
    }

    private async void ModToggle_Click(object sender, RoutedEventArgs e)
    {
        if (modsBusy || SelectedMod is not { } mod) return;
        var on = !mod.Enabled;
        var success = $"{mod.Title} is {(on ? "on" : "off")} from the next start.";
        _mods?.Preview(mod, on);
        ModsList.Items.Refresh();
        ShowSelectedMod();
        ShowModsStatus(success, error: false);
        await ChangeModsAsync(on ? "enable" : "disable", mod.Name, success: success);
    }

    private async void ModOption_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (sender is not ComboBox { DataContext: ModOption option, SelectedItem: ModChoice choice } list ||
            choice.Value == option.Value || SelectedMod is not { } mod) return;
        if (modsBusy)
        {
            list.SelectedValue = option.Value;
            return;
        }
        await ChangeModsAsync("option", mod.Name, $"{option.Key}={choice.Value}",
            success: $"{mod.Title}: {option.Title} is {choice.Label} from the next start.");
    }

    private async void ModRemove_Click(object sender, RoutedEventArgs e)
    {
        if (modsBusy || SelectedMod is not { } mod) return;
        var answer = MessageBox.Show(this, $"Remove {mod.Title}? Its folder is deleted from this PC.",
            "Remove mod", MessageBoxButton.YesNo, MessageBoxImage.Question);
        if (answer == MessageBoxResult.Yes)
            await ChangeModsAsync("remove", mod.Name, success: $"{mod.Title} removed.");
    }

    private async void InstallModZip_Click(object sender, RoutedEventArgs e)
    {
        if (modsBusy) return;
        var picker = new OpenFileDialog { Title = "Choose a mod's ZIP", Filter = "ZIP files|*.zip|All files|*.*" };
        if (picker.ShowDialog(this) == true) await InstallModAsync(picker.FileName);
    }

    private async void InstallModFolder_Click(object sender, RoutedEventArgs e)
    {
        if (modsBusy) return;
        var picker = new OpenFolderDialog { Title = "Choose a mod's folder (the one with mod.toml)" };
        if (picker.ShowDialog(this) == true) await InstallModAsync(picker.FolderName);
    }

    private async Task InstallModAsync(string path)
    {
        if (await ChangeModsAsync("install", path: path) is { } error && error.EndsWith(" is already installed"))
        {
            var name = error[..^" is already installed".Length];
            var answer = MessageBox.Show(this, $"{name} is already installed. Replace it with this copy?",
                "Install mod", MessageBoxButton.YesNo, MessageBoxImage.Question);
            if (answer == MessageBoxResult.Yes) await ChangeModsAsync("install", value: "replace", path: path);
        }
    }

    private void OpenModsFolder_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null) return;
        var folder = Path.Combine(layout.UserRoot, "mods");
        Directory.CreateDirectory(folder);
        OpenUrl(folder);
    }

    private void ModPage_Click(object sender, RoutedEventArgs e)
    {
        if (SelectedMod is not { HasUrl: true } mod || !Uri.TryCreate(mod.Url, UriKind.Absolute, out var url) ||
            url.Scheme is not ("http" or "https")) return;
        OpenUrl(url.AbsoluteUri);
    }

    private const double ModsBrowserMinimum = 206;

    private void ModsFit_SizeChanged(object sender, SizeChangedEventArgs e) => FitModsBrowser();

    private void ModsFit_ScrollChanged(object sender, ScrollChangedEventArgs e)
    {
        if (e.ViewportHeightChange != 0 || e.ExtentHeightChange != 0) FitModsBrowser();
    }

    private void FitModsBrowser()
    {
        if (ModsPanel.Visibility != Visibility.Visible || ModsBrowser.Visibility != Visibility.Visible) return;
        var spare = BodyScroll.ViewportHeight - BodyStack.ActualHeight - BodyStack.Margin.Top - BodyStack.Margin.Bottom;
        var height = Math.Max(ModsBrowserMinimum, ModsBrowser.ActualHeight + spare);
        if (Math.Abs(height - ModsBrowser.Height) > 1) ModsBrowser.Height = height;
    }

    private void ModFacts_Click(object sender, RoutedEventArgs e)
    {
        _modFactsShown = !_modFactsShown;
        ShowModFacts();
    }

    private void ShowModFacts()
    {
        ModFactsText.Visibility = _modFactsShown ? Visibility.Visible : Visibility.Collapsed;
        ModFactsButton.Content = _modFactsShown ? "Hide details" : "Details";
        System.Windows.Automation.AutomationProperties.SetName(ModFactsButton,
            _modFactsShown ? "Hide the mod's technical details" : "Show the mod's technical details");
    }

    private void ModsList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        _modImage = 0;
        ShowSelectedMod();
    }

    private void ModImagePrevious_Click(object sender, RoutedEventArgs e) => StepModImage(-1);

    private void ModImageNext_Click(object sender, RoutedEventArgs e) => StepModImage(1);

    private void StepModImage(int step)
    {
        if (SelectedMod is not { Images.Count: > 1 } mod) return;
        _modImage = (_modImage + step + mod.Images.Count) % mod.Images.Count;
        ShowSelectedMod();
    }

    private void ShowSelectedMod()
    {
        var mod = SelectedMod;
        ModDetail.DataContext = null;
        ModDetail.DataContext = mod;
        ModDetail.Visibility = mod is null ? Visibility.Hidden : Visibility.Visible;
        var images = mod?.Images ?? [];
        ModImagePanel.Visibility = images.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        ModImageControls.Visibility = images.Count > 1 ? Visibility.Visible : Visibility.Collapsed;
        ModImageCount.Text = $"{_modImage + 1} of {images.Count}";
        ModImage.Source = images.Count > 0 ? LoadModImage(images[Math.Min(_modImage, images.Count - 1)]) : null;
    }

    private static BitmapImage? LoadModImage(string path)
    {
        try
        {
            var image = new BitmapImage();
            image.BeginInit();
            image.CacheOption = BitmapCacheOption.OnLoad;
            image.CreateOptions = BitmapCreateOptions.IgnoreColorProfile;
            image.DecodePixelWidth = 520;
            image.UriSource = new Uri(path);
            image.EndInit();
            image.Freeze();
            return image;
        }
        catch (Exception ex) when (ex is IOException or NotSupportedException or UriFormatException or InvalidOperationException)
        {
            return null;
        }
    }

    private async Task<string?> ChangeModsAsync(string action, string name = "", string value = "",
        string path = "", string? success = null)
    {
        modsBusy = true;
        var saveBefore = _mods?.Save;
        if (action == "list") _modsSaveChange = "";
        if (action is not ("enable" or "disable"))
            ShowModsStatus(action switch
            {
                "list" => "Reading mods…",
                "install" => "Installing…",
                _ => "Updating…"
            }, error: false);
        string? failure = null;
        try
        {
            var status = await RunModsToolAsync(action, name, value, path);
            var selected = SelectedMod?.Name;
            if (status.Installed.Count > 0)
            {
                selected = status.Installed[0];
                success = status.Installed.Count == 1
                    ? $"{status.Mods.FirstOrDefault(m => m.Name == selected)?.Title ?? selected} installed. Switch it on to play it."
                    : $"Installed {string.Join(", ", status.Installed)}. Switch them on to play them.";
            }
            if (status.AlsoEnabled.Count > 0)
                success += $" It needs {string.Join(", ", status.AlsoEnabled)}, which is on now too.";
            if (status.SaveChangeText(saveBefore) is { Length: > 0 } change) _modsSaveChange = change;
            ApplyMods(status, selected, success);
        }
        catch (Exception ex)
        {
            failure = ex.Message;
            try { ApplyMods(await RunModsToolAsync("list"), SelectedMod?.Name, ex.Message, error: true); }
            catch { ShowModsStatus(ex.Message, error: true); }
            AppendLog($"Mods: {ex.Message}");
        }
        finally
        {
            modsBusy = false;
        }
        return failure;
    }

    private void ShowModsStatus(string? message, bool error)
    {
        ModsStatusText.Text = error && !string.IsNullOrEmpty(message)
            ? char.ToUpperInvariant(message[0]) + message[1..] + (message.EndsWith('.') ? "" : ".")
            : message ?? "";
        ModsStatusText.Foreground = (System.Windows.Media.Brush)FindResource(error ? "AmberBrush" : "MutedBrush");
    }

    private void ApplyMods(ModsStatus status, string? selected, string? message, bool error = false)
    {
        _mods = status;
        ModsSaveText.Text = status.Notice(_modsSaveChange);
        ModsSaveText.Visibility = ModsSaveText.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        ModsList.ItemsSource = status.Mods;
        ModsList.SelectedItem = status.Mods.FirstOrDefault(m => m.Name == selected) ?? status.Mods.FirstOrDefault();
        ModsEmptyText.Visibility = status.Mods.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        ModsBrowser.Visibility = status.Mods.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        ShowSelectedMod();
        ShowModsStatus(message, error);
    }

    private string FindPythonForTools()
    {
        if (layout is not null)
        {
            var config = Path.Combine(layout.SourceRoot, "config", "release-toolchain.json");
            if (File.Exists(config))
            {
                try
                {
                    using var doc = JsonDocument.Parse(File.ReadAllText(config));
                    if (doc.RootElement.TryGetProperty("python", out var py))
                    {
                        var candidate = Path.GetFullPath(Path.Combine(layout.SourceRoot,
                            py.GetProperty("install_path").GetString()!,
                            py.GetProperty("executable").GetString()!));
                        if (File.Exists(candidate)) return candidate;
                    }
                }
                catch (Exception ex) when (ex is IOException or JsonException or KeyNotFoundException) { }
            }
        }
        return "python.exe";
    }

    private async Task<ModsStatus> RunModsToolAsync(string action, string name = "", string value = "", string path = "")
    {
        if (layout is null)
            throw new InvalidOperationException("Release source is not ready.");
        var script = layout.Tool("lavender.py");
        if (!File.Exists(script))
            throw new InvalidOperationException("tools/lavender.py is missing from this installation.");

        var start = new ProcessStartInfo
        {
            FileName = FindPythonForTools(),
            WorkingDirectory = layout.SourceRoot,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
        };
        start.Environment["PYTHONUTF8"] = "1";
        start.ArgumentList.Add(script);
        start.ArgumentList.Add("mods");
        start.ArgumentList.Add(action);
        if (action == "install")
        {
            if (path.Length > 0) start.ArgumentList.Add(path);
            if (string.Equals(value, "replace", StringComparison.OrdinalIgnoreCase))
                start.ArgumentList.Add("--replace");
        }
        else if (action == "option")
        {
            if (name.Length > 0) start.ArgumentList.Add(name);
            var eq = value.IndexOf('=');
            if (eq > 0)
            {
                start.ArgumentList.Add(value[..eq]);
                start.ArgumentList.Add(value[(eq + 1)..]);
            }
        }
        else
        {
            if (name.Length > 0) start.ArgumentList.Add(name);
        }
        start.ArgumentList.Add("--state-root");
        start.ArgumentList.Add(layout.UserRoot);
        start.ArgumentList.Add("--json");

        using var process = Process.Start(start)
            ?? throw new InvalidOperationException("Windows could not start mod management.");
        var output = process.StandardOutput.ReadToEndAsync();
        var error = process.StandardError.ReadToEndAsync();
        await process.WaitForExitAsync();
        var stderr = (await error).Trim();
        var status = ModsStatus.Parse(await output);
        if (process.ExitCode != 0 || status is null || status.Error is not null)
            throw new InvalidOperationException(status?.Error ?? (string.IsNullOrWhiteSpace(stderr) ? "Mod management stopped." : stderr));
        return status;
    }
}
