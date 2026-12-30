using System.IO;
using System.Windows;
using LavenderShift.Launcher.Setup;
using LavenderShift.Launcher.Updates;

namespace LavenderShift.Launcher;

// Self-update for binary releases: downloads the newer release from GitHub,
// verifies its SHA-256 digest, swaps the launcher & runtime files beside the
// running executable while leaving data/user (game files, TU2, saves,
// settings, mods) and portable.txt untouched, then restarts.
public partial class MainWindow
{
    private AvailableUpdate? _update;
    private bool _updateChecked;
    private CancellationTokenSource? _updateCancel;

    private string? ReleaseJson =>
        GameInstaller.FindConfigDirectory(AppContext.BaseDirectory) is { } dir
            ? Path.Combine(dir, "release.json")
            : layout is null ? null : Path.Combine(layout.SourceRoot, "config", "release.json");

    // Released binary builds only; a source checkout updates with git.
    private bool CanUpdate =>
        ReleaseJson is { } json
        && File.Exists(json)
        && GameInstaller.FindCheckoutRoot(AppContext.BaseDirectory) is null;

    private async void ReportUpdateAndCleanUp()
    {
        var arguments = Environment.GetCommandLineArgs();
        var updated = Array.IndexOf(arguments, LauncherUpdate.UpdatedArgument);
        if (updated > 0 && updated + 1 < arguments.Length)
            AppendLog($"Updated from Lavender Shift {arguments[updated + 1]}. Your game files, saves and settings were kept.");
        try { await LauncherUpdate.CleanUpAsync(LauncherUpdate.InstalledLauncher()); }
        catch (Exception ex) { AppendLog($"Could not remove the previous release's files: {ex.Message}"); }
    }

    private async Task CheckForUpdateAsync()
    {
        if (_updateChecked || !CanUpdate || !LauncherUpdate.CheckEnabled || ReleaseJson is not { } json) return;
        _updateChecked = true;
        try
        {
            using var client = LauncherUpdate.CreateClient(CurrentReleaseVersion());
            _update = await LauncherUpdate.CheckAsync(client, json, CancellationToken.None);
        }
        catch (Exception ex)
        {
            AppendLog($"Could not check for updates: {ex.Message}");
            return;
        }
        if (_update is null) return;
        UpdateButtonText.Text = $"Update to {_update.Version}";
        System.Windows.Automation.AutomationProperties.SetName(UpdateButton, UpdateButtonText.Text);
        UpdateButton.ToolTip = $"Lavender Shift {_update.Version} is available. Your game files, saves and settings are kept.";
        UpdateButton.Visibility = Visibility.Visible;
        AppendLog($"Lavender Shift {_update.Version} is available: {_update.ReleaseUrl}");
    }

    private string CurrentReleaseVersion() =>
        ReleaseJson is { } json && LauncherUpdate.ReadRelease(json) is { } release ? release.Version : InstallLayout.Version;

    private async void UpdateButton_Click(object sender, RoutedEventArgs e)
    {
        if (_update is not { } update) return;
        if (mode is Mode.Running or Mode.Playing || modsBusy)
        {
            MessageBox.Show(this, "Close the game and wait for setup to finish, then update.", "Update",
                MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        var size = update.Size > 0 ? $" ({update.Size / (1024.0 * 1024.0):0} MB)" : "";
        var answer = MessageBox.Show(this,
            $"Download Lavender Shift {update.Version}{size} from GitHub and restart the launcher?\n\n" +
            "Your extracted game files, Title Update v2, saves and settings stay untouched.\n\n" +
            "Choose No to read what's new first.",
            "Update Lavender Shift", MessageBoxButton.YesNoCancel, MessageBoxImage.Question);
        if (answer == MessageBoxResult.No && !string.IsNullOrEmpty(update.ReleaseUrl))
            OpenReleasePage(update.ReleaseUrl);
        if (answer != MessageBoxResult.Yes) return;

        var installed = LauncherUpdate.InstalledLauncher();
        try { LauncherUpdate.EnsureWritable(installed); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            MessageBox.Show(this,
                $"The launcher's folder cannot be changed ({installed}). Move the launcher to a folder you own, " +
                "such as Documents or D:\\Games, or download the new release from GitHub.", "Update",
                MessageBoxButton.OK, MessageBoxImage.Warning);
            OpenReleasePage(update.ReleaseUrl);
            return;
        }

        UpdateButton.IsEnabled = false;
        SetMode(Mode.Running);
        HeadlineText.Text = $"Updating to {update.Version}";
        SetSubhead("Downloading from GitHub. Your game files, saves and settings stay in place.");
        AppendLog($"Downloading {update.AssetName} {update.Version} from {update.AssetUrl}");
        var staging = LauncherUpdate.StagingRoot(installed);
        try
        {
            _updateCancel?.Dispose();
            _updateCancel = new CancellationTokenSource();
            using var client = LauncherUpdate.CreateClient(CurrentReleaseVersion());
            var progress = new Progress<double>(fraction =>
                Dispatcher.BeginInvoke(() => SetProgress((int)(fraction * 100), $"Downloading Lavender Shift {update.Version}.")));
            var download = await LauncherUpdate.DownloadAsync(client, update, staging, progress, _updateCancel.Token);
            AppendLog($"SHA-256 matches the release: {update.Sha256}");
            SetProgress(100, "Installing the new release.");
            var unpacked = await LauncherUpdate.UnpackAsync(download, staging, _updateCancel.Token);
            LauncherUpdate.Swap(LauncherUpdate.Plan(unpacked, installed));
            AppendLog($"Installed Lavender Shift {update.Version}. Restarting.");
            LauncherUpdate.Restart(installed, Environment.GetCommandLineArgs()[1..], CurrentReleaseVersion());
            Application.Current.Shutdown();
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            try { if (Directory.Exists(staging)) Directory.Delete(staging, recursive: true); }
            catch (Exception cleanup) when (cleanup is IOException or UnauthorizedAccessException) { }
            AppendLog($"Update failed: {ex.Message}");
            UpdateButton.IsEnabled = true;
            SetMode(layout?.IsReady() == true ? Mode.Ready : Mode.NeedsSetup);
            MessageBox.Show(this, $"The update did not finish; this installation is unchanged.\n\n{ex.Message}",
                "Update failed", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private static void OpenReleasePage(string url)
    {
        if (Uri.TryCreate(url, UriKind.Absolute, out var uri) && uri.Scheme == Uri.UriSchemeHttps) OpenUrl(url);
    }
}
