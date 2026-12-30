using System.Diagnostics;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;
using Avalonia.Threading;
using LavenderShift.Launcher.Sharing;

namespace LavenderShift.Launcher.Desktop;

// Android: build APK via tools/lavender.py android and share over Wi-Fi (TCP 47625 / UDP 47626) or USB adb.
public partial class MainWindow
{
    private AndroidShare? _androidShare;
    private string? _adbDevice;

    private async Task LoadAndroidPanelAsync()
    {
        RefreshAndroidPanel();
        await DetectAdbDeviceAsync();
    }

    private void RefreshAndroidPanel()
    {
        if (_installation is null) return;
        var apk = _installation.AndroidApk;
        var built = File.Exists(apk);
        if (built)
        {
            var info = new FileInfo(apk);
            AndroidApkText.Text = $"{apk}\n{info.Length / (1024.0 * 1024.0):0} MB, built {info.LastWriteTime:g}.";
        }
        else
        {
            AndroidApkText.Text = "Not built yet. Building compiles Lavender Shift for Android (about 15 GB of disk). "
                + "Requires the Android SDK / NDK (ANDROID_HOME or downloaded by tools/lavender_android.py doctor --install).";
        }
        AndroidBuildButton.Content = built ? "Build again" : "Build APK";
        AndroidBuildButton.IsEnabled = !_busy && _installation.HasPythonBackend;
        AndroidShowButton.IsEnabled = built;
        AndroidSaveButton.IsEnabled = built;
        AndroidShareButton.IsEnabled = !_busy && built;
        AndroidShareButton.Content = _androidShare is null ? "Share on Wi-Fi" : "Stop sharing";
        AndroidUsbButton.IsVisible = _adbDevice is not null;
        AndroidUsbButton.IsEnabled = !_busy && built && _androidShare is null && _installation.HasPythonBackend;
    }

    private void AndroidShow_Click(object? sender, RoutedEventArgs e)
    {
        if (_installation is not null && File.Exists(_installation.AndroidApk)) Installation.Reveal(_installation.AndroidApk);
    }

    private async void AndroidSave_Click(object? sender, RoutedEventArgs e)
    {
        if (_installation is null || !File.Exists(_installation.AndroidApk)) return;
        var file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
        {
            Title = "Save a copy of the Android package",
            SuggestedFileName = "LavenderShift.apk",
            DefaultExtension = "apk",
            FileTypeChoices = [new FilePickerFileType("Android package") { Patterns = ["*.apk"] }],
        });
        if (file?.TryGetLocalPath() is not { } destination) return;
        try
        {
            var source = _installation.AndroidApk;
            await Task.Run(() => File.Copy(source, destination, overwrite: true));
            AndroidStatusText.Text = $"Saved {destination}. Copy it to the device and open it there to install.";
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            AndroidStatusText.Text = $"The copy failed: {error.Message}";
        }
    }

    private async void AndroidShare_Click(object? sender, RoutedEventArgs e)
    {
        if (_androidShare is not null)
        {
            StopAndroidShare();
            AndroidStatusText.Text = "Sharing stopped.";
            return;
        }
        if (_installation is not { } installation || !File.Exists(installation.AndroidApk)) return;
        var addresses = AndroidShare.LocalAddresses();
        if (addresses.Count == 0)
        {
            AndroidStatusText.Text = "This computer is not on a local network. Connect it to the same Wi-Fi or router as the device.";
            return;
        }
        ShareContent content;
        try
        {
            content = await Task.Run(() => AndroidShareContent.Build(installation.Root, installation.StateRoot));
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            AndroidStatusText.Text = $"The game files cannot be read: {error.Message}";
            RefreshAndroidPanel();
            return;
        }
        var groups = content.Groups;
        var share = new AndroidShare(installation.AndroidApk, groups, new { version = Installation.Version });
        share.Activity += message => Dispatcher.UIThread.Post(() =>
        {
            AndroidStatusText.Text = message;
            AppendLog(message);
        });
        try { share.Start(); }
        catch (Exception error) when (error is System.Net.Sockets.SocketException or UnauthorizedAccessException)
        {
            share.Dispose();
            AndroidStatusText.Text = $"Sharing could not start: {error.Message}";
            return;
        }
        _androidShare = share;
        var url = share.PageUrl(addresses[0]);
        AndroidQrImage.Source = QrCode.Encode(url).ToBitmap();
        AndroidQrPanel.IsVisible = true;
        AndroidCodeText.Text = share.Code[..3] + " " + share.Code[3..];
        AndroidUrlText.Text = $"Without the camera, open {url} in the device's browser." +
            (addresses.Count > 1 ? $" This computer is also at {string.Join(", ", addresses.Skip(1))}." : "") +
            $" On the device, the app finds this computer by itself, or enter {addresses[0]}.";
        AndroidCodePanel.IsVisible = true;
        var total = groups.Sum(group => group.Bytes);
        AndroidStatusText.Text = $"Sharing: {string.Join(", ", groups.Select(group => group.Label))} " +
            $"({total / (1024.0 * 1024 * 1024):0.0} GB). " + (Installation.IsLinux
                ? "If a firewall is on (ufw, firewalld), allow TCP 47625 and UDP 47626 on your local network."
                : Installation.IsMac ? "macOS may ask to allow incoming connections: allow them."
                : "Windows may ask to allow the launcher on private networks: allow it.");
        AppendLog($"Sharing the Android package and game files at {url}.");
        RefreshAndroidPanel();
    }

    private void StopAndroidShare()
    {
        _androidShare?.Dispose();
        _androidShare = null;
        AndroidQrPanel.IsVisible = false;
        AndroidQrImage.Source = null;
        AndroidCodePanel.IsVisible = false;
        RefreshAndroidPanel();
    }

    private string? FindAdb()
    {
        var name = Installation.IsWindows ? "adb.exe" : "adb";
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        var roots = new List<string?>
        {
            Environment.GetEnvironmentVariable("ANDROID_HOME"),
            Environment.GetEnvironmentVariable("ANDROID_SDK_ROOT"),
            Installation.IsMac ? Path.Combine(home, "Library", "Android", "sdk") : Path.Combine(home, "Android", "Sdk"),
            _installation is null ? null : Path.Combine(_installation.Root, ".local", "toolchain", "android-sdk"),
        };
        var found = roots.Where(root => !string.IsNullOrWhiteSpace(root))
            .Select(root => Path.Combine(root!, "platform-tools", name)).FirstOrDefault(File.Exists);
        if (found is not null) return found;
        return (Environment.GetEnvironmentVariable("PATH") ?? "").Split(Path.PathSeparator)
            .Where(folder => folder.Length > 0).Select(folder => Path.Combine(folder, name)).FirstOrDefault(File.Exists);
    }

    private async Task DetectAdbDeviceAsync()
    {
        _adbDevice = null;
        AndroidUsbButton.IsVisible = false;
        if (FindAdb() is not { } adb) return;
        try
        {
            var output = await Task.Run(() =>
            {
                using var process = Process.Start(new ProcessStartInfo(adb, "devices")
                    { UseShellExecute = false, RedirectStandardOutput = true, CreateNoWindow = true })!;
                var text = process.StandardOutput.ReadToEnd();
                if (!process.WaitForExit(10000)) process.Kill();
                return text;
            });
            _adbDevice = output.Split('\n').Skip(1)
                .Select(line => line.Trim().Split('\t'))
                .Where(parts => parts.Length == 2 && parts[1] == "device")
                .Select(parts => parts[0]).FirstOrDefault();
        }
        catch (Exception error) when (error is System.ComponentModel.Win32Exception or InvalidOperationException) { }
        if (_adbDevice is not null && _panel == Panel.Android)
            RefreshAndroidPanel();
    }

    private async void AndroidBuild_Click(object? sender, RoutedEventArgs e)
    {
        if (_installation is null || _busy) return;
        if (await Dialog.AskAsync(this, "Build Android APK",
                "Compile Lavender Shift for Android from this computer's build? "
                + "Requires the Android NDK and platform-tools.",
                "Build APK", "Cancel") != "Build APK")
            return;
        StopAndroidShare();
        SetBusy(true);
        AndroidStatusText.Text = "Building Android APK…";
        ProgressPanel.IsVisible = true;
        SetProgress(-1, "Building Lavender Shift for Android…");
        _cancel = new CancellationTokenSource();
        var code = await _installation.RunAsync(["android", "build", "--jobs", Environment.ProcessorCount.ToString()],
            ev => Dispatcher.UIThread.Post(() => SetProgress(ev.Percent, ev.Message)),
            AppendLog, _cancel.Token);
        _cancel = null;
        ProgressPanel.IsVisible = false;
        AndroidStatusText.Text = code == 0 && File.Exists(_installation.AndroidApk)
            ? "Android APK built. Click Share on Wi-Fi or Save a copy."
            : $"Android build failed (exit {code}). Open Logs for details.";
        SetBusy(false);
        RefreshAndroidPanel();
    }

    private async void AndroidUsb_Click(object? sender, RoutedEventArgs e)
    {
        if (_installation is null || _busy || _adbDevice is not { } device) return;
        StopAndroidShare();
        SetBusy(true);
        AndroidStatusText.Text = $"Installing to {device} over USB…";
        ProgressPanel.IsVisible = true;
        SetProgress(-1, $"Installing APK & game files to {device}…");
        _cancel = new CancellationTokenSource();
        var code = await _installation.RunAsync(["android", "--serial", device, "install"], _ => { }, AppendLog, _cancel.Token);
        if (code == 0)
            code = await _installation.RunAsync(["android", "--serial", device, "push-data", "--user-root", _installation.StateRoot],
                _ => { }, AppendLog, _cancel.Token);
        _cancel = null;
        ProgressPanel.IsVisible = false;
        AndroidStatusText.Text = code == 0
            ? $"Installed on {device}. Launch Lavender Shift on the device."
            : $"USB install failed (exit {code}).";
        SetBusy(false);
        RefreshAndroidPanel();
    }
}
