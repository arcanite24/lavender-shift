using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Input;
using LavenderShift.Launcher.Setup;

namespace LavenderShift.Launcher;

public partial class App : Application
{
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool AttachConsole(int dwProcessId);

    private const int AttachParentProcess = -1;

    // Supports headless binary-release verbs (--recomplauncher-prepare, --play,
    // --portable), quick-start when the game is already ready, and full GUI
    // setup/management when Shift is held or --launcher is passed.
    protected override async void OnStartup(StartupEventArgs e)
    {
        var args = LaunchArgs.Parse(e.Args);
        var launcherDir = AppContext.BaseDirectory;
        var portable = PortableMode.IsRequested(launcherDir, e.Args);

        if (args.IsHeadlessPrepare)
        {
            AttachConsole(AttachParentProcess);
            var exitCode = await RunHeadlessPrepareAsync(args, launcherDir, portable);
            Shutdown(exitCode);
            return;
        }

        if (args.Play)
        {
            var exitCode = await RunHeadlessPlayAsync(launcherDir, portable);
            if (exitCode is not null)
            {
                Shutdown(exitCode.Value);
                return;
            }
        }

        base.OnStartup(e);
        var hasWheelSelfTest = e.Args.Any(arg => string.Equals(arg, "--wheel-selftest", StringComparison.OrdinalIgnoreCase));
        var wantLauncher = args.ForceLauncher || hasWheelSelfTest || (Keyboard.Modifiers & ModifierKeys.Shift) != 0;
        if (!wantLauncher && GameStarter.TryQuickStart())
        {
            Shutdown();
            return;
        }
        new MainWindow().Show();
    }

    private static async Task<int> RunHeadlessPrepareAsync(LaunchArgs args, string launcherDir, bool portable)
    {
        try
        {
            if (portable)
            {
                var dataRoot = PortableMode.DataRoot(launcherDir);
                PortableMode.EnsureWritable(dataRoot);
                PortableMode.ApplyToEnvironment(dataRoot);
            }
            using var stdout = new StreamWriter(Console.OpenStandardOutput()) { AutoFlush = true };
            using var stderr = new StreamWriter(Console.OpenStandardError()) { AutoFlush = true };
            return await GameInstaller.RunHeadlessPrepareAsync(
                args.PreparePath!, args.TitleUpdatePath, launcherDir, portable,
                stdout, stderr, CancellationToken.None);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            try { await Console.Error.WriteLineAsync($"error: {ex.Message}"); } catch (IOException) { }
            return 1;
        }
    }

    private static async Task<int?> RunHeadlessPlayAsync(string launcherDir, bool portable)
    {
        try
        {
            var gameExe = GameInstaller.FindGameExecutable(launcherDir);
            if (gameExe is null) return null;

            var dataRoot = GameInstaller.ResolveDataRoot(launcherDir, portable);
            if (portable)
            {
                PortableMode.EnsureWritable(dataRoot);
                PortableMode.ApplyToEnvironment(dataRoot);
            }

            var status = GameInstaller.GetStatus(dataRoot);
            if (!status.Ready) return null;

            var startInfo = GameInstaller.CreateGameStartInfo(gameExe, dataRoot, status.GameRoot, status.TitleUpdateRoot);
            using var process = Process.Start(startInfo);
            if (process is null) return 1;
            await process.WaitForExitAsync();
            return process.ExitCode;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            AttachConsole(AttachParentProcess);
            try { await Console.Error.WriteLineAsync($"error: {ex.Message}"); } catch (IOException) { }
            return 1;
        }
    }
}
