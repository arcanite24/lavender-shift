using System.Diagnostics;
using Avalonia;
using LavenderShift.Launcher.Setup;

namespace LavenderShift.Launcher.Desktop;

internal static class Program
{
    [STAThread]
    public static int Main(string[] args)
    {
        var parsed = LaunchArgs.Parse(args);
        var portable = parsed.Portable || Installation.PortableRequested;

        // Headless Quiver / RecompLauncher Easy-Setup verb: extract + verify FH2 ISO & TU2.
        if (parsed.IsHeadlessPrepare)
        {
            if (portable) Installation.PreparePortable();
            return GameInstaller.RunHeadlessPrepareAsync(
                parsed.PreparePath!,
                parsed.TitleUpdatePath,
                Installation.LauncherDirectory,
                portable,
                Console.Out,
                Console.Error,
                CancellationToken.None).GetAwaiter().GetResult();
        }

        // Headless --play verb: launch FH2 TU2 + Native ForzaTech directly without opening GUI.
        if (parsed.Play)
        {
            if (portable) Installation.PreparePortable();
            var dir = Installation.LauncherDirectory;
            var exe = GameInstaller.FindGameExecutable(dir);
            if (exe is null)
            {
                Console.Error.WriteLine("error: lavender_shift executable not found beside launcher.");
                return 1;
            }
            var dataRoot = Installation.ResolvePreferredDataRoot(dir, portable);
            try
            {
                var startInfo = GameInstaller.CreateGameStartInfo(exe, dataRoot);
                using var process = Process.Start(startInfo);
                if (process is null)
                {
                    Console.Error.WriteLine("error: failed to start lavender_shift.");
                    return 1;
                }
                process.WaitForExit();
                return process.ExitCode;
            }
            catch (Exception error)
            {
                Console.Error.WriteLine($"error: {error.Message}");
                return 1;
            }
        }

        return BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    public static AppBuilder BuildAvaloniaApp() =>
        AppBuilder.Configure<App>().UsePlatformDetect().WithInterFont().LogToTrace();
}
