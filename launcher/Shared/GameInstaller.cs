using System.Buffers.Binary;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace LavenderShift.Launcher.Setup;

public sealed record InstallProgress(string Stage, int Percent, string Message);

public sealed record GameSourceScan(
    string? DiscSource,
    string? TitleUpdateSource,
    IReadOnlyList<string> Notes);

public sealed record InstallStatus(
    bool BaseGameReady,
    bool TitleUpdateReady,
    string GameRoot,
    string TitleUpdateRoot)
{
    public bool Ready => BaseGameReady && TitleUpdateReady;
}

/// <summary>Binary-release game importer and verifier shared by the WPF and
/// Avalonia launchers for Lavender Shift (Forza Horizon 2, Title ID 4D530AA4,
/// USA disc media 7C7779D1 + Title Update v2 media 54FD9324). Uses built-in
/// read-only XDVDFS and STFS readers; no compiler toolchain is required.</summary>
public static class GameInstaller
{
    public const string TitleIdHex = "4D530AA4";
    public const uint Fh2TitleId = 0x4D530AA4u;
    public const uint Fh2DiscMediaId = 0x7C7779D1u;
    public const uint Fh2UpdateMediaId = 0x54FD9324u;
    public const string SystemUpdateFolder = "$SystemUpdate";

    // Verified SHA-256 hashes of the supported FH2 USA disc modules and TU2
    // patches (matching tools/lavender_setup.py).
    public static readonly IReadOnlyDictionary<string, string> SupportedDiscModules =
        new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
        {
            ["default.xex"] = "516B04D7C69313CC581062E44030AF3636F689E7F09EED1A709E4319F031FEB7",
            ["XMediaFacade_default.xex"] = "1B0801641622F04390ECE6CDC0E2D1C0AF3AEE47CAD59EC5C4999A3A3EA56490",
            ["SpeechFacade_default.xex"] = "275ED7039B08F3D9BFB0FB690B641DC9D97323E73BCF7A4618C84C0306227878",
        };

    public static readonly IReadOnlyDictionary<string, string> SupportedUpdatePatches =
        new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
        {
            ["default.xexp"] = "7D7DD5DE3142CA10A1F20F202C4275CA3BD763117A59B7A6A65F364BF52296C9",
            ["SpeechFacade_default.xexp"] = "E524C76E947F34A822BB785FBF791A137C307DD0B34EF7CDE9E291F66F336B5F",
            ["XMediaFacade_default.xexp"] = "E629891D5697AEF11761225AC8C4BD51F41947E62DFABF9B405473623250BC1F",
        };

    private static readonly byte[] XdvdfsMagic = Encoding.ASCII.GetBytes("MICROSOFT*XBOX*MEDIA");
    private static readonly long[] PartitionOffsets = [0L, 0x2080000L, 0xFD90000L, 0x18300000L];
    private const int SectorSize = 2048;
    private const int StfsBlockSize = 0x1000;
    private const int StfsPerTable = 170;

    // ---- Layout discovery (binary release first, dev checkout fallback) ----

    public static string? FindConfigDirectory(string launcherDir)
    {
        var candidates = new List<string>
        {
            Path.Combine(launcherDir, "config"),
            Path.GetFullPath(Path.Combine(launcherDir, "..", "Resources", "config")),
        };
        if (FindCheckoutRoot(launcherDir) is { } repo)
            candidates.Add(Path.Combine(repo, "config"));
        return candidates.FirstOrDefault(Directory.Exists);
    }

    public static string? FindGameExecutable(string launcherDir)
    {
        var exeName = OperatingSystem.IsWindows() ? "lavender_shift.exe" : "lavender_shift";
        var candidates = new List<string>
        {
            Path.Combine(launcherDir, exeName),
            Path.Combine(launcherDir, "bin", exeName),
            Path.GetFullPath(Path.Combine(launcherDir, "..", "Resources", exeName)),
        };
        if (FindCheckoutRoot(launcherDir) is { } repo)
            candidates.Add(Path.Combine(repo, "out", "build", $"{BuildPreset()}-release", exeName));
        return candidates.FirstOrDefault(File.Exists);
    }

    public static string? FindArchiveExtractor(string launcherDir)
    {
        var exeName = OperatingSystem.IsWindows()
            ? "lavender_shift_archive_extract.exe"
            : "lavender_shift_archive_extract";
        var candidates = new List<string>
        {
            Path.Combine(launcherDir, exeName),
            Path.Combine(launcherDir, "bin", exeName),
            Path.GetFullPath(Path.Combine(launcherDir, "..", "Resources", exeName)),
        };
        if (FindCheckoutRoot(launcherDir) is { } repo)
            candidates.Add(Path.Combine(repo, "out", "build", $"{BuildPreset()}-release", exeName));
        return candidates.FirstOrDefault(File.Exists);
    }

    public static string? FindCheckoutRoot(string startDirectory)
    {
        var current = Path.GetFullPath(startDirectory);
        for (var i = 0; i < 8; i++)
        {
            if (File.Exists(Path.Combine(current, "CMakeLists.txt"))
                && File.Exists(Path.Combine(current, "src", "main.cpp"))
                && File.Exists(Path.Combine(current, "lavender_shift_manifest.toml")))
                return current;
            var parent = Directory.GetParent(current);
            if (parent is null) break;
            current = parent.FullName;
        }
        return null;
    }

    public static string DiscGameRoot(string dataRoot)
    {
        // Checkout layout uses .local/game/disc when dataRoot is .local/user.
        var parent = Path.GetDirectoryName(Path.TrimEndingDirectorySeparator(Path.GetFullPath(dataRoot)));
        if (parent is not null && string.Equals(Path.GetFileName(dataRoot), "user", StringComparison.OrdinalIgnoreCase))
        {
            var sibling = Path.Combine(parent, "game", "disc");
            if (Directory.Exists(sibling)) return sibling;
        }
        return Path.Combine(dataRoot, "game", "disc");
    }

    public static string TitleUpdateRoot(string dataRoot)
    {
        var parent = Path.GetDirectoryName(Path.TrimEndingDirectorySeparator(Path.GetFullPath(dataRoot)));
        if (parent is not null && string.Equals(Path.GetFileName(dataRoot), "user", StringComparison.OrdinalIgnoreCase))
        {
            var sibling = Path.Combine(parent, "game", "update");
            if (Directory.Exists(sibling)) return sibling;
        }
        return Path.Combine(dataRoot, "game", "update");
    }

    public static string ResolveGameRoot(string dataRoot)
    {
        var env = Environment.GetEnvironmentVariable("LAVENDER_SHIFT_GAME_ROOT");
        return !string.IsNullOrWhiteSpace(env) ? Path.GetFullPath(env) : DiscGameRoot(dataRoot);
    }

    public static string ResolveDataRoot(string launcherDir, bool portableRequested, string? preferredInstallRoot = null)
    {
        if (portableRequested)
            return Path.Combine(Path.TrimEndingDirectorySeparator(Path.GetFullPath(launcherDir)), "data");
        var env = Environment.GetEnvironmentVariable("LAVENDER_SHIFT_STATE_ROOT")
                  ?? Environment.GetEnvironmentVariable("LAVENDER_SHIFT_INSTALL_ROOT");
        if (!string.IsNullOrWhiteSpace(env))
            return Path.GetFullPath(env);
        if (!string.IsNullOrWhiteSpace(preferredInstallRoot))
            return Path.GetFullPath(preferredInstallRoot);
        if (FindCheckoutRoot(launcherDir) is { } repo)
            return Path.Combine(repo, ".local", "user");
        return DefaultUserDataRoot();
    }

    public static string DefaultUserDataRoot()
    {
        if (OperatingSystem.IsWindows())
        {
            var local = Environment.GetEnvironmentVariable("LOCALAPPDATA") is { Length: > 0 } l
                ? l : Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            return Path.Combine(local, "LavenderShift");
        }
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        if (OperatingSystem.IsMacOS())
            return Path.Combine(home, "Library", "Application Support", "LavenderShift");
        var xdg = Environment.GetEnvironmentVariable("XDG_DATA_HOME");
        return Path.Combine(string.IsNullOrWhiteSpace(xdg) ? Path.Combine(home, ".local", "share") : xdg, "LavenderShift");
    }

    public static string BuildPreset()
    {
        if (OperatingSystem.IsWindows()) return "win-amd64";
        if (OperatingSystem.IsMacOS())
            return RuntimeInformation.ProcessArchitecture == Architecture.X64 ? "mac-amd64" : "mac-arm64";
        return "linux-amd64";
    }

    // ---- Readiness checks ----

    public static InstallStatus GetStatus(string dataRoot, string? gameRootOverride = null)
    {
        var gameRoot = gameRootOverride ?? ResolveGameRoot(dataRoot);
        var tuRoot = TitleUpdateRoot(dataRoot);
        return new InstallStatus(
            BaseGameReady: IsBaseGameReady(gameRoot),
            TitleUpdateReady: IsTitleUpdateReady(tuRoot),
            GameRoot: gameRoot,
            TitleUpdateRoot: tuRoot);
    }

    public static bool IsBaseGameReady(string gameRoot)
    {
        if (Directory.Exists(gameRoot + ".extracting") || !Directory.Exists(gameRoot)) return false;
        foreach (var (name, expected) in SupportedDiscModules)
        {
            var path = Path.Combine(gameRoot, name);
            if (!File.Exists(path)) return false;
            if (string.Equals(name, "default.xex", StringComparison.OrdinalIgnoreCase) &&
                !string.Equals(Sha256File(path), expected, StringComparison.OrdinalIgnoreCase))
                return false;
        }
        return true;
    }

    public static bool IsTitleUpdateReady(string titleUpdateRoot)
    {
        if (Directory.Exists(titleUpdateRoot + ".extracting") || !Directory.Exists(titleUpdateRoot)) return false;
        foreach (var (name, expected) in SupportedUpdatePatches)
        {
            var path = Path.Combine(titleUpdateRoot, name);
            if (!File.Exists(path)) return false;
            if (!string.Equals(Sha256File(path), expected, StringComparison.OrdinalIgnoreCase))
                return false;
        }
        return true;
    }

    // ---- Auto-scan for single-folder or dropped ISO + TU2 ----

    public static GameSourceScan ScanFolder(string folder)
    {
        var notes = new List<string>();
        if (!Directory.Exists(folder))
            return new GameSourceScan(null, null, [$"Folder does not exist: {folder}"]);

        string? disc = null;
        string? tu = null;

        if (LooksLikeExtractedDisc(folder))
        {
            disc = folder;
            notes.Add($"Found extracted disc folder: {folder}");
        }
        else if (LooksLikeExtractedUpdate(folder))
        {
            tu = folder;
            notes.Add($"Found extracted title update folder: {folder}");
        }

        var queue = new Queue<(string Dir, int Depth)>();
        queue.Enqueue((folder, 0));
        while (queue.Count > 0 && (disc is null || tu is null))
        {
            var (dir, depth) = queue.Dequeue();
            IEnumerable<string> files;
            try { files = Directory.EnumerateFiles(dir); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { continue; }

            foreach (var file in files)
            {
                if (disc is null && file.EndsWith(".iso", StringComparison.OrdinalIgnoreCase) && HasXdvdfsMagic(file))
                {
                    disc = file;
                    notes.Add($"Found Xbox 360 ISO: {file}");
                }
                else if (tu is null && IsTitleUpdateFile(file))
                {
                    tu = file;
                    notes.Add($"Found FH2 title update package: {file}");
                }
            }

            if (depth >= 3) continue;
            IEnumerable<string> subdirs;
            try { subdirs = Directory.EnumerateDirectories(dir); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { continue; }

            foreach (var sub in subdirs)
            {
                var subName = Path.GetFileName(sub);
                if (string.Equals(subName, SystemUpdateFolder, StringComparison.OrdinalIgnoreCase)) continue;
                if (disc is null && LooksLikeExtractedDisc(sub))
                {
                    disc = sub;
                    notes.Add($"Found extracted disc folder: {sub}");
                    continue;
                }
                if (tu is null && LooksLikeExtractedUpdate(sub))
                {
                    tu = sub;
                    notes.Add($"Found extracted title update folder: {sub}");
                    continue;
                }
                queue.Enqueue((sub, depth + 1));
            }
        }

        if ((disc is null || tu is null) && Directory.GetParent(folder) is { } parent)
        {
            try
            {
                foreach (var file in Directory.EnumerateFiles(parent.FullName))
                {
                    if (disc is null && file.EndsWith(".iso", StringComparison.OrdinalIgnoreCase) && HasXdvdfsMagic(file))
                    {
                        disc = file;
                        notes.Add($"Found sibling Xbox 360 ISO: {file}");
                    }
                    else if (tu is null && IsTitleUpdateFile(file))
                    {
                        tu = file;
                        notes.Add($"Found sibling FH2 title update: {file}");
                    }
                }
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { }
        }

        return new GameSourceScan(disc, tu, notes);
    }

    public static bool IsIsoFile(string path) =>
        File.Exists(path) && path.EndsWith(".iso", StringComparison.OrdinalIgnoreCase) && HasXdvdfsMagic(path);

    public static bool IsTitleUpdateFile(string path)
    {
        if (!File.Exists(path)) return false;
        if (path.EndsWith(".iso", StringComparison.OrdinalIgnoreCase)) return false;
        if (path.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))
            return ZipContainsStfs(path);
        return FileStartsWithStfsMagic(path);
    }

    public static bool LooksLikeExtractedDisc(string folder) =>
        Directory.Exists(folder)
        && File.Exists(Path.Combine(folder, "default.xex"))
        && File.Exists(Path.Combine(folder, "SpeechFacade_default.xex"))
        && File.Exists(Path.Combine(folder, "XMediaFacade_default.xex"));

    public static bool LooksLikeExtractedUpdate(string folder) =>
        Directory.Exists(folder)
        && File.Exists(Path.Combine(folder, "default.xexp"))
        && File.Exists(Path.Combine(folder, "SpeechFacade_default.xexp"))
        && File.Exists(Path.Combine(folder, "XMediaFacade_default.xexp"));

    // ---- Installation pipeline ----

    public static async Task<InstallStatus> InstallAsync(
        string? discSource,
        string? titleUpdateSource,
        string dataRoot,
        IProgress<InstallProgress>? progress,
        CancellationToken cancellationToken)
    {
        Directory.CreateDirectory(dataRoot);
        var gameRoot = DiscGameRoot(dataRoot);
        var tuRoot = TitleUpdateRoot(dataRoot);

        if (!IsBaseGameReady(gameRoot))
        {
            if (string.IsNullOrWhiteSpace(discSource))
                throw new InvalidDataException("Select your Forza Horizon 2 (USA) disc image or extracted disc folder.");
            if (Directory.Exists(discSource))
            {
                await Task.Run(() => ExtractAndVerifyFolder(discSource, gameRoot, progress, cancellationToken),
                    cancellationToken);
            }
            else if (File.Exists(discSource))
            {
                await Task.Run(() => ExtractAndVerifyIso(discSource, gameRoot, progress, cancellationToken),
                    cancellationToken);
            }
            else
            {
                throw new FileNotFoundException($"Game source not found: {discSource}", discSource);
            }
        }
        else
        {
            progress?.Report(new InstallProgress("extract", 65, "Base game files already verified."));
        }

        if (!IsTitleUpdateReady(tuRoot))
        {
            if (string.IsNullOrWhiteSpace(titleUpdateSource))
                throw new InvalidDataException(
                    "Title Update v2 is required. Select the STFS package file, a ZIP holding it, or an extracted update folder.");
            await Task.Run(() => ExtractAndVerifyTitleUpdate(titleUpdateSource, tuRoot, progress, cancellationToken),
                cancellationToken);
        }
        else
        {
            progress?.Report(new InstallProgress("update", 95, "Title Update v2 already verified."));
        }

        foreach (var sub in new[] { "cache", "config", "crashes", "logs", "reports", "mods" })
            Directory.CreateDirectory(Path.Combine(dataRoot, sub));

        progress?.Report(new InstallProgress("ready", 100, "Ready to play."));
        return GetStatus(dataRoot, gameRoot);
    }

    // ---- Process creation for launching lavender_shift directly ----

    public static ProcessStartInfo CreateGameStartInfo(
        string gameExecutable,
        string dataRoot,
        string? gameRootOverride = null,
        string? updateRootOverride = null,
        IEnumerable<string>? extraArgs = null)
    {
        var gameRoot = gameRootOverride ?? ResolveGameRoot(dataRoot);
        var tuRoot = updateRootOverride ?? TitleUpdateRoot(dataRoot);
        if (!File.Exists(Path.Combine(gameRoot, "default.xex")))
            throw new FileNotFoundException(
                $"Base game files are missing at {gameRoot}. Import your FH2 USA ISO or extracted folder first.");
        if (!File.Exists(Path.Combine(tuRoot, "default.xexp")))
            throw new FileNotFoundException(
                $"FH2 Title Update v2 is missing at {tuRoot}. Import Title Update v2 first.");

        foreach (var sub in new[] { "cache", "config", "crashes", "logs", "reports" })
            Directory.CreateDirectory(Path.Combine(dataRoot, sub));

        var startInfo = new ProcessStartInfo
        {
            FileName = gameExecutable,
            WorkingDirectory = Path.GetDirectoryName(Path.GetFullPath(gameExecutable))!,
            UseShellExecute = false,
        };
        startInfo.Environment["LAVENDER_SHIFT_STATE_ROOT"] = Path.GetFullPath(dataRoot);
        startInfo.Environment["LAVENDER_SHIFT_GAME_ROOT"] = Path.GetFullPath(gameRoot);
        startInfo.ArgumentList.Add("--game_data_root=" + Path.GetFullPath(gameRoot));
        startInfo.ArgumentList.Add("--update_data_root=" + Path.GetFullPath(tuRoot));
        startInfo.ArgumentList.Add("--user_data_root=" + Path.GetFullPath(dataRoot));
        startInfo.ArgumentList.Add("--xex_apply_patches=true");
        startInfo.ArgumentList.Add("--gpu_backend=vulkan");
        if (extraArgs is not null)
        {
            foreach (var arg in extraArgs)
                startInfo.ArgumentList.Add(arg);
        }
        return startInfo;
    }

    // ---- Headless --recomplauncher-prepare runner ----

    public static async Task<int> RunHeadlessPrepareAsync(
        string inputPath,
        string? explicitTitleUpdate,
        string launcherDir,
        bool portableRequested,
        TextWriter output,
        TextWriter error,
        CancellationToken cancellationToken)
    {
        var dataRoot = ResolveDataRoot(launcherDir, portableRequested);

        string? discSource = null;
        string? tuSource = explicitTitleUpdate;
        if (Directory.Exists(inputPath))
        {
            var scan = ScanFolder(inputPath);
            discSource = scan.DiscSource;
            tuSource ??= scan.TitleUpdateSource;
            foreach (var note in scan.Notes)
                await output.WriteLineAsync(note);
        }
        else if (File.Exists(inputPath))
        {
            discSource = inputPath;
            if (string.IsNullOrWhiteSpace(tuSource) && Path.GetDirectoryName(inputPath) is { } parent)
            {
                var scan = ScanFolder(parent);
                tuSource = scan.TitleUpdateSource;
            }
        }
        else
        {
            await error.WriteLineAsync($"error: input path does not exist: {inputPath}");
            return 1;
        }

        var lastPct = -1;
        var progress = new Progress<InstallProgress>(p =>
        {
            if (p.Percent == lastPct && p.Stage != "ready") return;
            lastPct = p.Percent;
            output.WriteLine($"::lavender::{{\"stage\":\"{p.Stage}\",\"percent\":{p.Percent},\"message\":{JsonSerializer.Serialize(p.Message)}}}");
        });

        try
        {
            await InstallAsync(discSource, tuSource, dataRoot, progress, cancellationToken);
            return 0;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            await error.WriteLineAsync($"error: {ex.Message}");
            return 1;
        }
    }

    // ---- XDVDFS ISO & folder extraction ----

    private static void ExtractAndVerifyIso(
        string isoPath,
        string destination,
        IProgress<InstallProgress>? progress,
        CancellationToken ct)
    {
        progress?.Report(new InstallProgress("verify", 5, "Reading Xbox 360 disc image…"));
        using var disc = new XdvdfsImage(isoPath);
        var files = disc.ListFiles()
            .Where(entry => !entry.GuestPath.StartsWith(SystemUpdateFolder + "/", StringComparison.OrdinalIgnoreCase))
            .ToList();

        var names = files.Select(f => f.GuestPath).ToHashSet(StringComparer.OrdinalIgnoreCase);
        foreach (var req in SupportedDiscModules.Keys)
        {
            if (!names.Contains(req))
                throw new InvalidDataException($"The disc image has no {req}: not a supported Forza Horizon 2 (USA) disc.");
        }

        // Check default.xex and facades first so an unsupported disc fails in seconds.
        files.Sort((a, b) =>
        {
            var aMod = SupportedDiscModules.ContainsKey(a.GuestPath);
            var bMod = SupportedDiscModules.ContainsKey(b.GuestPath);
            if (aMod != bMod) return aMod ? -1 : 1;
            return a.Sector.CompareTo(b.Sector);
        });

        var staging = destination + ".extracting";
        ResetDirectory(staging);
        try
        {
            var total = files.Sum(f => (long)f.Size);
            long done = 0;
            for (var i = 0; i < files.Count; i++)
            {
                ct.ThrowIfCancellationRequested();
                var entry = files[i];
                var target = Path.Combine(staging, entry.GuestPath.Replace('/', Path.DirectorySeparatorChar));
                Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                var hash = disc.CopyFile(entry.Sector, entry.Size, target, ct);
                if (SupportedDiscModules.TryGetValue(entry.GuestPath, out var expected) &&
                    !string.Equals(hash, expected, StringComparison.OrdinalIgnoreCase))
                {
                    throw new InvalidDataException(
                        $"The disc image's {entry.GuestPath} is not the supported revision " +
                        $"(SHA-256 {hash[..16]}…, expected {expected[..16]}…). Lavender Shift supports the USA disc and TU2 only.");
                }
                done += entry.Size;
                if (i == 0 || i % 25 == 0 || done == total)
                {
                    var pct = total > 0 ? 10 + (int)(done * 55 / total) : 65;
                    progress?.Report(new InstallProgress("extract", pct,
                        $"Extracting game files ({done / 1e9:0.0} / {total / 1e9:0.0} GB)…"));
                }
            }
            AtomicReplaceDirectory(staging, destination);
        }
        catch
        {
            SafeDeleteDirectory(staging);
            throw;
        }
    }

    private static void ExtractAndVerifyFolder(
        string sourceFolder,
        string destination,
        IProgress<InstallProgress>? progress,
        CancellationToken ct)
    {
        progress?.Report(new InstallProgress("verify", 5, "Scanning extracted game folder…"));
        var root = Path.GetFullPath(sourceFolder);
        foreach (var (name, expected) in SupportedDiscModules)
        {
            var path = Path.Combine(root, name);
            if (!File.Exists(path))
                throw new InvalidDataException($"The game folder has no {name}.");
            var hash = Sha256File(path);
            if (!string.Equals(hash, expected, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException(
                    $"The game folder's {name} is not the supported FH2 USA revision.");
        }

        var files = new List<(string GuestPath, string FullPath, long Size)>();
        foreach (var fullPath in Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories))
        {
            var relative = Path.GetRelativePath(root, fullPath).Replace('\\', '/');
            if (relative.StartsWith(SystemUpdateFolder + "/", StringComparison.OrdinalIgnoreCase)) continue;
            var info = new FileInfo(fullPath);
            if ((info.Attributes & FileAttributes.ReparsePoint) != 0)
                throw new InvalidDataException($"Linked game files are not supported: {relative}");
            files.Add((relative, fullPath, info.Length));
        }

        var staging = destination + ".extracting";
        ResetDirectory(staging);
        try
        {
            var total = files.Sum(f => f.Size);
            long done = 0;
            for (var i = 0; i < files.Count; i++)
            {
                ct.ThrowIfCancellationRequested();
                var entry = files[i];
                var target = Path.Combine(staging, entry.GuestPath.Replace('/', Path.DirectorySeparatorChar));
                Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                CopyFile(entry.FullPath, target, ct);
                done += entry.Size;
                if (i == 0 || i % 25 == 0 || done == total)
                {
                    var pct = total > 0 ? 10 + (int)(done * 55 / total) : 65;
                    progress?.Report(new InstallProgress("extract", pct,
                        $"Copying game files ({done / 1e9:0.0} / {total / 1e9:0.0} GB)…"));
                }
            }
            AtomicReplaceDirectory(staging, destination);
        }
        catch
        {
            SafeDeleteDirectory(staging);
            throw;
        }
    }

    // ---- Built-in STFS Title Update v2 extraction ----

    private static void ExtractAndVerifyTitleUpdate(
        string source,
        string destination,
        IProgress<InstallProgress>? progress,
        CancellationToken ct)
    {
        progress?.Report(new InstallProgress("update", 70, "Verifying Title Update v2…"));
        var staging = destination + ".extracting";
        ResetDirectory(staging);
        try
        {
            if (Directory.Exists(source))
            {
                if (!LooksLikeExtractedUpdate(source))
                    throw new InvalidDataException("The selected folder does not contain Title Update v2 patches.");
                foreach (var fullPath in Directory.EnumerateFiles(source, "*", SearchOption.AllDirectories))
                {
                    ct.ThrowIfCancellationRequested();
                    var rel = Path.GetRelativePath(source, fullPath);
                    var dst = Path.Combine(staging, rel);
                    Directory.CreateDirectory(Path.GetDirectoryName(dst)!);
                    File.Copy(fullPath, dst, overwrite: true);
                }
            }
            else
            {
                var blob = ReadUpdatePackageBytes(source);
                var stfs = new StfsPackage(blob);
                if (stfs.TitleId != Fh2TitleId)
                    throw new InvalidDataException(
                        $"Title update is for title {stfs.TitleId:X8}, not Forza Horizon 2 ({Fh2TitleId:X8}).");
                if (stfs.MediaId != Fh2UpdateMediaId)
                    throw new InvalidDataException(
                        $"Title update is for media {stfs.MediaId:X8}; Lavender Shift supports TU2 ({Fh2UpdateMediaId:X8}).");

                progress?.Report(new InstallProgress("update", 82, "Extracting Title Update v2 files…"));
                foreach (var entry in stfs.Entries)
                {
                    ct.ThrowIfCancellationRequested();
                    var dst = Path.Combine(staging, entry.Path.Replace('/', Path.DirectorySeparatorChar));
                    if (entry.IsDirectory)
                    {
                        Directory.CreateDirectory(dst);
                        continue;
                    }
                    Directory.CreateDirectory(Path.GetDirectoryName(dst)!);
                    File.WriteAllBytes(dst, stfs.Read(entry));
                }
            }

            progress?.Report(new InstallProgress("update", 92, "Checking Title Update v2 hashes…"));
            foreach (var (name, expected) in SupportedUpdatePatches)
            {
                var path = Path.Combine(staging, name);
                if (!File.Exists(path))
                    throw new InvalidDataException($"The title update has no {name}.");
                var actual = Sha256File(path);
                if (!string.Equals(actual, expected, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException(
                        $"The title update's {name} is not the supported TU2 revision " +
                        $"(SHA-256 {actual[..16]}…, expected {expected[..16]}…).");
            }
            AtomicReplaceDirectory(staging, destination);
        }
        catch
        {
            SafeDeleteDirectory(staging);
            throw;
        }
    }

    private static byte[] ReadUpdatePackageBytes(string source)
    {
        if (!File.Exists(source))
            throw new FileNotFoundException($"Title update source not found: {source}", source);
        if (source.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))
        {
            using var archive = ZipFile.OpenRead(source);
            Span<byte> head = stackalloc byte[4];
            foreach (var entry in archive.Entries)
            {
                if (string.IsNullOrEmpty(entry.Name) || entry.Length < 0x400) continue;
                using var stream = entry.Open();
                if (stream.Read(head) == 4 && IsStfsMagic(head))
                {
                    using var ms = new MemoryStream((int)entry.Length);
                    ms.Write(head);
                    stream.CopyTo(ms);
                    return ms.ToArray();
                }
            }
            throw new InvalidDataException($"{Path.GetFileName(source)} holds no Xbox 360 STFS title-update package.");
        }
        return File.ReadAllBytes(source);
    }

    private static bool IsStfsMagic(ReadOnlySpan<byte> head) =>
        head.SequenceEqual("LIVE"u8) || head.SequenceEqual("PIRS"u8) || head.SequenceEqual("CON "u8);

    private static bool FileStartsWithStfsMagic(string path)
    {
        try
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            if (stream.Length < 0x400) return false;
            Span<byte> head = stackalloc byte[4];
            return stream.Read(head) == 4 && IsStfsMagic(head);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return false; }
    }

    private static bool ZipContainsStfs(string zipPath)
    {
        try
        {
            using var archive = ZipFile.OpenRead(zipPath);
            Span<byte> head = stackalloc byte[4];
            foreach (var entry in archive.Entries)
            {
                if (string.IsNullOrEmpty(entry.Name) || entry.Length < 0x400) continue;
                using var stream = entry.Open();
                if (stream.Read(head) == 4 && IsStfsMagic(head)) return true;
            }
            return false;
        }
        catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException)
        {
            return false;
        }
    }

    // ---- Low-level file, STFS & XDVDFS helpers ----

    private static bool HasXdvdfsMagic(string path)
    {
        try
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            Span<byte> buf = stackalloc byte[20];
            foreach (var offset in PartitionOffsets)
            {
                var target = offset + 32L * SectorSize;
                if (target + buf.Length > stream.Length) continue;
                stream.Position = target;
                if (stream.Read(buf) == buf.Length && buf.SequenceEqual(XdvdfsMagic))
                    return true;
            }
            return false;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return false; }
    }

    public static string Sha256File(string path)
    {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 20);
        return Convert.ToHexString(SHA256.HashData(stream));
    }

    private static void CopyFile(string source, string destination, CancellationToken ct)
    {
        var buffer = new byte[4 << 20];
        using var input = new FileStream(source, FileMode.Open, FileAccess.Read, FileShare.Read, buffer.Length);
        using var output = new FileStream(destination, FileMode.Create, FileAccess.Write, FileShare.None, buffer.Length);
        int read;
        while ((read = input.Read(buffer, 0, buffer.Length)) > 0)
        {
            ct.ThrowIfCancellationRequested();
            output.Write(buffer, 0, read);
        }
    }

    private static void ResetDirectory(string path)
    {
        SafeDeleteDirectory(path);
        Directory.CreateDirectory(path);
    }

    private static void SafeDeleteDirectory(string path)
    {
        try { if (Directory.Exists(path)) Directory.Delete(path, recursive: true); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    private static void AtomicReplaceDirectory(string staging, string destination)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(destination))!);
        if (Directory.Exists(destination))
            Directory.Delete(destination, recursive: true);
        Directory.Move(staging, destination);
    }

    private sealed class StfsPackage
    {
        public sealed record Entry(
            string Name, string Path, bool IsDirectory, bool Contiguous,
            int ValidBlocks, int AllocatedBlocks, int StartBlock, int Size);

        private readonly byte[] _data;
        private readonly int _perTable;
        private readonly int _baseOffset;

        public uint TitleId { get; }
        public uint MediaId { get; }
        public List<Entry> Entries { get; }

        public StfsPackage(byte[] data)
        {
            _data = data;
            if (data.Length < 0x3A0 || !IsStfsMagic(data.AsSpan(0, 4)))
                throw new InvalidDataException("The title update is not a valid STFS package.");
            var headerSize = BinaryPrimitives.ReadInt32BigEndian(data.AsSpan(0x340, 4));
            MediaId = BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(0x354, 4));
            TitleId = BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(0x360, 4));
            var volume = data.AsSpan(0x379, 0x24);
            var flags = volume[2];
            var tableBlocks = BinaryPrimitives.ReadUInt16LittleEndian(volume.Slice(3, 2));
            var tableStart = volume[5] | (volume[6] << 8) | (volume[7] << 16);
            _perTable = (flags & 1) != 0 ? 1 : 2;
            _baseOffset = (headerSize + StfsBlockSize - 1) & ~(StfsBlockSize - 1);
            Entries = ReadFileTable(tableStart, tableBlocks);
        }

        private int Backing(int block)
        {
            var step = StfsPerTable;
            var result = block;
            for (var i = 0; i < 3; i++)
            {
                result += ((block + step) / step) * _perTable;
                if (block < step) break;
                step *= StfsPerTable;
            }
            return result;
        }

        private int Offset(int block) => _baseOffset + Backing(block) * StfsBlockSize;

        private int NextBlock(int block)
        {
            var group = block / StfsPerTable;
            var table = Backing(group * StfsPerTable) - _perTable;
            var at = _baseOffset + table * StfsBlockSize + (block % StfsPerTable) * 0x18;
            return (_data[at + 21] << 16) | (_data[at + 22] << 8) | _data[at + 23];
        }

        private List<int> Blocks(int start, int count, bool contiguous)
        {
            var result = new List<int>(count);
            if (contiguous)
            {
                for (var i = 0; i < count; i++) result.Add(start + i);
                return result;
            }
            var block = start;
            for (var i = 0; i < count; i++)
            {
                result.Add(block);
                block = NextBlock(block);
            }
            return result;
        }

        private List<Entry> ReadFileTable(int tableStart, int tableBlocks)
        {
            var raw = new List<byte>(tableBlocks * StfsBlockSize);
            foreach (var b in Blocks(tableStart, tableBlocks, false))
                raw.AddRange(_data.AsSpan(Offset(b), StfsBlockSize).ToArray());

            var temp = new List<(string Name, bool IsDir, bool Contig, int Valid, int Alloc, int Start, short Parent, int Size)>();
            for (var i = 0; i + 0x40 <= raw.Count; i += 0x40)
            {
                if (raw[i] == 0) break;
                var flags = raw[i + 0x28];
                var nameLen = flags & 0x3F;
                var name = Encoding.Latin1.GetString(raw.GetRange(i, nameLen).ToArray());
                var valid = raw[i + 0x29] | (raw[i + 0x2A] << 8) | (raw[i + 0x2B] << 16);
                var alloc = raw[i + 0x2C] | (raw[i + 0x2D] << 8) | (raw[i + 0x2E] << 16);
                var start = raw[i + 0x2F] | (raw[i + 0x30] << 8) | (raw[i + 0x31] << 16);
                var parent = (short)((raw[i + 0x32] << 8) | raw[i + 0x33]);
                var size = (raw[i + 0x34] << 24) | (raw[i + 0x35] << 16) | (raw[i + 0x36] << 8) | raw[i + 0x37];
                temp.Add((name, (flags & 0x80) != 0, (flags & 0x40) != 0, valid, alloc, start, parent, size));
            }

            var result = new List<Entry>(temp.Count);
            for (var i = 0; i < temp.Count; i++)
            {
                var parts = new List<string> { temp[i].Name };
                var parent = temp[i].Parent;
                while (parent >= 0 && parent < temp.Count)
                {
                    parts.Add(temp[parent].Name);
                    parent = temp[parent].Parent;
                }
                parts.Reverse();
                var t = temp[i];
                result.Add(new Entry(t.Name, string.Join('/', parts), t.IsDir, t.Contig, t.Valid, t.Alloc, t.Start, t.Size));
            }
            return result;
        }

        public byte[] Read(Entry entry)
        {
            var count = entry.AllocatedBlocks > 0 ? entry.AllocatedBlocks : entry.ValidBlocks;
            var output = new byte[entry.Size];
            var written = 0;
            foreach (var block in Blocks(entry.StartBlock, count, entry.Contiguous))
            {
                var toCopy = Math.Min(StfsBlockSize, entry.Size - written);
                if (toCopy <= 0) break;
                Buffer.BlockCopy(_data, Offset(block), output, written, toCopy);
                written += toCopy;
            }
            return output;
        }
    }

    private sealed class XdvdfsImage : IDisposable
    {
        private readonly FileStream _stream;
        private readonly long _partitionOffset;
        private readonly uint _rootSector;
        private readonly uint _rootSize;

        public XdvdfsImage(string path)
        {
            _stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 20);
            var found = false;
            Span<byte> header = stackalloc byte[28];
            foreach (var offset in PartitionOffsets)
            {
                var pos = offset + 32L * SectorSize;
                if (pos + header.Length > _stream.Length) continue;
                _stream.Position = pos;
                if (_stream.Read(header) == header.Length && header[..20].SequenceEqual(XdvdfsMagic))
                {
                    _partitionOffset = offset;
                    _rootSector = BinaryPrimitives.ReadUInt32LittleEndian(header[20..24]);
                    _rootSize = BinaryPrimitives.ReadUInt32LittleEndian(header[24..28]);
                    found = true;
                    break;
                }
            }
            if (!found)
            {
                _stream.Dispose();
                throw new InvalidDataException("This file is not an Xbox 360 disc image (XDVDFS magic not found).");
            }
        }

        public List<(string GuestPath, uint Sector, uint Size)> ListFiles()
        {
            var results = new List<(string, uint, uint)>();
            var pending = new Stack<(string Prefix, uint Sector, uint Size)>();
            pending.Push(("", _rootSector, _rootSize));

            while (pending.Count > 0)
            {
                var (prefix, sector, size) = pending.Pop();
                if (size == 0) continue;
                var table = new byte[size];
                _stream.Position = _partitionOffset + sector * (long)SectorSize;
                _stream.ReadExactly(table);

                var stack = new Stack<int>();
                var seen = new HashSet<int>();
                stack.Push(0);
                while (stack.Count > 0)
                {
                    var pos = stack.Pop();
                    if (!seen.Add(pos) || pos + 14 > table.Length) continue;
                    var left = BinaryPrimitives.ReadUInt16LittleEndian(table.AsSpan(pos, 2));
                    var right = BinaryPrimitives.ReadUInt16LittleEndian(table.AsSpan(pos + 2, 2));
                    if (left == 0xFFFF && right == 0xFFFF) continue;

                    var start = BinaryPrimitives.ReadUInt32LittleEndian(table.AsSpan(pos + 4, 4));
                    var length = BinaryPrimitives.ReadUInt32LittleEndian(table.AsSpan(pos + 8, 4));
                    var attrs = table[pos + 12];
                    var nameLen = table[pos + 13];
                    if (pos + 14 + nameLen > table.Length) continue;
                    var name = Encoding.Latin1.GetString(table, pos + 14, nameLen);

                    if (left != 0) stack.Push(left * 4);
                    if (right != 0) stack.Push(right * 4);

                    var fullPath = prefix + name;
                    if ((attrs & 0x10) != 0)
                        pending.Push((fullPath + "/", start, length));
                    else
                        results.Add((fullPath, start, length));
                }
            }
            return results;
        }

        public string CopyFile(uint sector, uint size, string destination, CancellationToken ct)
        {
            var buffer = new byte[4 << 20];
            using var hasher = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
            using var output = new FileStream(destination, FileMode.Create, FileAccess.Write, FileShare.None, buffer.Length);
            _stream.Position = _partitionOffset + sector * (long)SectorSize;
            long remaining = size;
            while (remaining > 0)
            {
                ct.ThrowIfCancellationRequested();
                var toRead = (int)Math.Min(remaining, buffer.Length);
                var read = _stream.Read(buffer, 0, toRead);
                if (read <= 0)
                    throw new EndOfStreamException("The disc image ended unexpectedly while extracting files.");
                hasher.AppendData(buffer, 0, read);
                output.Write(buffer, 0, read);
                remaining -= read;
            }
            return Convert.ToHexString(hasher.GetHashAndReset());
        }

        public void Dispose() => _stream.Dispose();
    }
}
