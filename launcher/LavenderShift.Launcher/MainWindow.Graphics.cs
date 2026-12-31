using System.IO;
using System.Windows;
using System.Windows.Controls;
using LavenderShift.Launcher.Setup;

namespace LavenderShift.Launcher;

// Native ForzaTech display & graphics settings panel (matching Pinyon Shift's
// WPF Settings panel, plus Next-Gen & Retail Next-Gen presets and SOTA upscalers).
// Reads/writes <user>/config/lavender_shift.toml directly so binary releases work
// instantaneously without Python.
public partial class MainWindow
{
    private bool graphicsOpen;
    private bool loadingGraphics;

    private string GameConfigPath => Path.Combine(layout!.UserRoot, "config", "lavender_shift.toml");
    private string GameConfigBackupPath => GameConfigPath + ".bak";

    private void GraphicsSettingsButton_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || mode is not (Mode.Ready or Mode.Playing)) return;
        if (graphicsOpen)
        {
            graphicsOpen = false;
            SetMode(mode);
            return;
        }
        CloseSubPanels();
        graphicsOpen = true;
        HideFailure();
        LoadGraphicsSettings();
        SetMode(mode);
    }

    private void CloseGraphicsButton_Click(object sender, RoutedEventArgs e)
    {
        graphicsOpen = false;
        SetMode(mode);
    }

    private static string SelectedTag(ComboBox box, string fallback) =>
        (box.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? fallback;

    private static void SelectTag(ComboBox box, string value)
    {
        foreach (var item in box.Items.OfType<ComboBoxItem>())
        {
            if (string.Equals(item.Tag?.ToString(), value, StringComparison.OrdinalIgnoreCase))
            {
                box.SelectedItem = item;
                return;
            }
        }
    }

    private void LoadGraphicsSettings()
    {
        if (layout is null) return;
        loadingGraphics = true;
        try
        {
            var map = Xb1AssetImporter.ReadTomlFlat(GameConfigPath);
            string Get(string key, string fallback) =>
                map.TryGetValue(key, out var v) && v.Length > 0 ? v : fallback;
            bool GetBool(string key, bool fallback) =>
                map.TryGetValue(key, out var v) ? !string.Equals(v, "false", StringComparison.OrdinalIgnoreCase) : fallback;

            SelectTag(RendererComboBox, Get("lavender_native_renderer", "native"));
            SelectTag(NativeQualityComboBox, Get("lavender_native_renderer_quality", "4"));
            var tw = Get("lavender_native_target_width", "0");
            var th = Get("lavender_native_target_height", "0");
            SelectTag(TargetResolutionComboBox,
                tw is "1280" or "1920" or "2560" or "3840" && th is "720" or "1080" or "1440" or "2160"
                    ? $"{tw}x{th}" : "0x0");
            var fs = GetBool("fullscreen", true);
            var borderless = GetBool("present_borderless", true);
            SelectTag(DisplayModeComboBox, fs ? (borderless ? "borderless" : "fullscreen") : "windowed");
            SelectTag(VsyncModeComboBox, Get("present_vsync_mode", GetBool("vsync", false) ? "on" : "off"));
            SelectTag(OutputScalingComboBox, Get("present_effect", Get("swap_post_effect", "bilinear")));
            SelectTag(FpsLimitComboBox, Get("host_present_fps_limit", "0"));
            NativeAudioCheckBox.IsChecked = GetBool("lavender_native_audio", true);
            HorPlusCheckBox.IsChecked = GetBool("lavender_hor_plus", false);
            GraphicsStatusText.Text = "More settings (incl. live split-view preview & HD Cliffs) in game: press F6.";
            UpdateGraphicsSummaryLine();
            UpdateHardwareRecommendationUi();
        }
        finally
        {
            loadingGraphics = false;
        }
    }

    private Dictionary<string, string> BuildGraphicsTomlUpdates()
    {
        var renderer = SelectedTag(RendererComboBox, "native");
        var quality = SelectedTag(NativeQualityComboBox, "4");
        var resTag = SelectedTag(TargetResolutionComboBox, "0x0");
        var (tw, th) = resTag.Split('x') is [var ws, var hs] && int.TryParse(ws, out _) && int.TryParse(hs, out _)
            ? (ws, hs) : ("0", "0");
        var disp = SelectedTag(DisplayModeComboBox, "borderless");
        var fs = disp != "windowed";
        var borderless = disp == "borderless";
        var vsyncMode = SelectedTag(VsyncModeComboBox, "off");
        var vsyncBool = vsyncMode is "on" or "adaptive";
        var upscaler = SelectedTag(OutputScalingComboBox, "bilinear");
        var fpsLimit = SelectedTag(FpsLimitComboBox, "0");
        return new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
        {
            ["lavender_native_renderer"] = $"\"{renderer}\"",
            ["lavender_native_renderer_quality"] = quality,
            ["lavender_native_renderer_bypass_stage"] = "4",
            ["lavender_native_target_width"] = tw,
            ["lavender_native_target_height"] = th,
            ["fullscreen"] = fs ? "true" : "false",
            ["present_borderless"] = borderless ? "true" : "false",
            ["present_vsync_mode"] = $"\"{vsyncMode}\"",
            ["vsync"] = vsyncBool ? "true" : "false",
            ["present_effect"] = $"\"{upscaler}\"",
            ["swap_post_effect"] = $"\"{upscaler}\"",
            ["host_present_fps_limit"] = fpsLimit,
            ["lavender_native_audio"] = NativeAudioCheckBox.IsChecked == true ? "true" : "false",
            ["lavender_hor_plus"] = HorPlusCheckBox.IsChecked == true ? "true" : "false",
        };
    }

    private void GraphicsChoice_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!loadingGraphics) UpdateGraphicsSummaryLine();
    }

    private void UpdateGraphicsSummaryLine()
    {
        if (ResolutionLineText is null || RendererComboBox is null) return;
        var renderer = SelectedTag(RendererComboBox, "native") == "xenos"
            ? "Xenos (Xbox 360 legacy renderer)"
            : $"Native ForzaTech Vulkan 1.3 ({(NativeQualityComboBox.SelectedItem as ComboBoxItem)?.Content ?? "Retail Pure"})";
        var res = (TargetResolutionComboBox.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "Desktop";
        var scaling = (OutputScalingComboBox.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "Bilinear";
        var fps = SelectedTag(FpsLimitComboBox, "0");
        ResolutionLineText.Text = $"{renderer} · {res} · Scaling: {scaling}"
            + (fps == "0" ? " · Unlocked FPS" : $" · {fps} FPS cap");
    }

    private void UpdateHardwareRecommendationUi()
    {
        if (HardwareText is null) return;
        if (hardwareInfo is null)
        {
            HardwareText.Text = "Vulkan 1.3 GPU recommended. Defaults use Native ForzaTech (Retail Pure).";
            RecommendationText.Text = "";
            UseRecommendedButton.IsEnabled = true;
            return;
        }
        HardwareText.Text = HardwareCheck.Describe(hardwareInfo);
        var rec = HardwareCheck.Recommend(hardwareInfo);
        RecommendationText.Text = $"Recommended: {rec.Label}. {rec.Reason}"
            + (rec.Warning is { } w ? $" {w}" : "");
        UseRecommendedButton.Content = $"Use {rec.Label}";
        UseRecommendedButton.IsEnabled = true;
    }

    private void UseRecommendedButton_Click(object sender, RoutedEventArgs e)
    {
        loadingGraphics = true;
        try
        {
            SelectTag(RendererComboBox, "native");
            var preset = hardwareInfo is not null ? HardwareCheck.Recommend(hardwareInfo).Preset : "4";
            SelectTag(NativeQualityComboBox, preset);
            SelectTag(TargetResolutionComboBox, "0x0");
            SelectTag(DisplayModeComboBox, "borderless");
            SelectTag(VsyncModeComboBox, "off");
            SelectTag(FpsLimitComboBox, "0");
            NativeAudioCheckBox.IsChecked = true;
            HorPlusCheckBox.IsChecked = false;
        }
        finally
        {
            loadingGraphics = false;
        }
        UpdateGraphicsSummaryLine();
        GraphicsStatusText.Text = "Recommended Native ForzaTech defaults selected. Click Save to apply.";
    }

    private void SaveGraphicsButton_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null) return;
        try
        {
            Xb1AssetImporter.WriteTomlUpdates(GameConfigPath, BuildGraphicsTomlUpdates());
            graphicsOpen = false;
            SetMode(mode);
            SetSubhead("Graphics settings saved. They apply at the next start.");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            GraphicsStatusText.Text = "Could not save settings: " + ex.Message;
        }
    }

    private void ResetGraphicsButton_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null) return;
        if (MessageBox.Show(this,
                "Reset Lavender Shift graphics settings to Native ForzaTech defaults? Your current lavender_shift.toml will be backed up first.",
                "Reset graphics settings", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes)
            return;
        try
        {
            if (File.Exists(GameConfigPath)) File.Copy(GameConfigPath, GameConfigBackupPath, overwrite: true);
            UseRecommendedButton_Click(sender, e);
            Xb1AssetImporter.WriteTomlUpdates(GameConfigPath, BuildGraphicsTomlUpdates());
            GraphicsStatusText.Text = "Reset to Native ForzaTech defaults (backup saved).";
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            GraphicsStatusText.Text = "Reset failed: " + ex.Message;
        }
    }

    private void RestoreGraphicsButton_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || !File.Exists(GameConfigBackupPath))
        {
            GraphicsStatusText.Text = "No settings backup found.";
            return;
        }
        try
        {
            File.Copy(GameConfigBackupPath, GameConfigPath, overwrite: true);
            LoadGraphicsSettings();
            GraphicsStatusText.Text = "Backup restored. Applies at the next start.";
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            GraphicsStatusText.Text = "Restore failed: " + ex.Message;
        }
    }
}
