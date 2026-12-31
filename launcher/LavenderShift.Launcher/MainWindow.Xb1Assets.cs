using System.IO;
using System.Windows;
using LavenderShift.Launcher.Setup;
using Microsoft.Win32;

namespace LavenderShift.Launcher;

// Optional Forza Horizon 2 (Xbox One) HD Asset Pack panel: link an extracted dump
// folder in place (0 GB extra disk) or import a clean media/ subset from a folder
// or archive (.zip, .rar, .7z) into <user>/xb1-assets/.
public partial class MainWindow
{
    private bool xb1Open;
    private bool xb1Busy;
    private CancellationTokenSource? xb1Cancel;

    private void Xb1PackButton_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || mode is not (Mode.Ready or Mode.Playing)) return;
        if (xb1Open && !xb1Busy)
        {
            xb1Open = false;
            SetMode(mode);
            return;
        }
        CloseSubPanels();
        xb1Open = true;
        HideFailure();
        RefreshXb1Panel();
        SetMode(mode);
    }

    private void CloseXb1Button_Click(object sender, RoutedEventArgs e)
    {
        if (xb1Busy) return;
        xb1Open = false;
        SetMode(mode);
    }

    private void RefreshXb1Panel()
    {
        if (layout is null) return;
        var configured = Xb1AssetImporter.ReadConfiguredRoot(GameConfigPath);
        var status = Xb1AssetImporter.Inspect(configured);
        Xb1PathText.Text = string.IsNullOrWhiteSpace(configured)
            ? "No Xbox One dump configured"
            : configured;
        Xb1SummaryText.Text = status.Summary;
        Xb1ClearButton.IsEnabled = !xb1Busy && !string.IsNullOrWhiteSpace(configured);
        Xb1EnableRetailNextGenButton.IsEnabled = !xb1Busy && status.IsValid;
        Xb1EnableNextGenButton.IsEnabled = !xb1Busy && status.IsValid;
        Xb1LinkFolderButton.IsEnabled = !xb1Busy;
        Xb1ImportFolderButton.IsEnabled = !xb1Busy;
        Xb1ImportArchiveButton.IsEnabled = !xb1Busy;
        Xb1ProgressPanel.Visibility = xb1Busy ? Visibility.Visible : Visibility.Collapsed;
        Xb1PackButton.Content = status.IsValid ? "HD Pack: on" : "HD Pack";
    }

    private void Xb1LinkFolder_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || xb1Busy) return;
        var folder = BrowseFolder("Choose your extracted Forza Horizon 2 (Xbox One) dump folder");
        if (folder is null) return;
        LinkXb1DumpFolder(folder);
    }

    private void LinkXb1DumpFolder(string folder)
    {
        if (layout is null) return;
        try
        {
            var status = Xb1AssetImporter.LinkFolder(folder, GameConfigPath);
            Xb1ActionStatusText.Text = $"Linked Xbox One HD Asset Pack ({status.Summary}). Switch to Retail Next-Gen or Next-Gen to enable it.";
            RefreshXb1Panel();
        }
        catch (Exception ex)
        {
            Xb1ActionStatusText.Text = ex.Message;
        }
    }

    private async void Xb1ImportFolder_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || xb1Busy) return;
        var folder = BrowseFolder("Choose your extracted Forza Horizon 2 (Xbox One) dump folder to import");
        if (folder is null) return;
        await RunXb1ImportAsync(folder);
    }

    private async void Xb1ImportArchive_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || xb1Busy) return;
        var dialog = new OpenFileDialog
        {
            Title = "Choose your Forza Horizon 2 (Xbox One) dump archive",
            Filter = "Archives (*.zip;*.rar;*.7z)|*.zip;*.rar;*.7z|All files (*.*)|*.*",
            CheckFileExists = true,
        };
        if (dialog.ShowDialog(this) != true) return;
        await RunXb1ImportAsync(dialog.FileName);
    }

    private async Task RunXb1ImportAsync(string sourcePath)
    {
        if (layout is null || xb1Busy) return;
        xb1Busy = true;
        xb1Cancel?.Dispose();
        xb1Cancel = new CancellationTokenSource();
        Xb1ActionStatusText.Text = "Starting Xbox One HD Asset Pack import…";
        Xb1ProgressBar.Value = 0;
        Xb1ProgressText.Text = "Preparing…";
        RefreshXb1Panel();
        var progress = new Progress<InstallProgress>(p => Dispatcher.BeginInvoke(() =>
        {
            Xb1ProgressBar.Value = p.Percent;
            Xb1ProgressText.Text = $"{p.Percent}% · {p.Message}";
            AppendLog($"[{p.Stage}] {p.Message}");
        }));
        try
        {
            var status = await Xb1AssetImporter.ImportAsync(
                sourcePath, layout.UserRoot, GameConfigPath, progress, xb1Cancel.Token);
            Xb1ActionStatusText.Text = $"Imported successfully ({status.Summary}). Retail Pure remains untouched until you choose Retail Next-Gen or Next-Gen.";
        }
        catch (OperationCanceledException)
        {
            Xb1ActionStatusText.Text = "Import cancelled.";
        }
        catch (Exception ex)
        {
            Xb1ActionStatusText.Text = "Import failed: " + ex.Message;
        }
        finally
        {
            xb1Busy = false;
            xb1Cancel?.Dispose();
            xb1Cancel = null;
            RefreshXb1Panel();
        }
    }

    private void Xb1CancelImport_Click(object sender, RoutedEventArgs e) => xb1Cancel?.Cancel();

    private void Xb1EnableRetailNextGen_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || xb1Busy) return;
        Xb1AssetImporter.SetQualityPreset(GameConfigPath, 7);
        Xb1ActionStatusText.Text = "Quality preset set to Retail Next-Gen (7). Applies at the next start.";
    }

    private void Xb1EnableNextGen_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || xb1Busy) return;
        Xb1AssetImporter.SetQualityPreset(GameConfigPath, 6);
        Xb1ActionStatusText.Text = "Quality preset set to Next-Gen (6). Applies at the next start.";
    }

    private void Xb1Clear_Click(object sender, RoutedEventArgs e)
    {
        if (layout is null || xb1Busy) return;
        Xb1AssetImporter.ClearConfiguredRoot(GameConfigPath);
        Xb1ActionStatusText.Text = "Disconnected Xbox One HD Asset Pack. The game will use standard Xbox 360 assets.";
        RefreshXb1Panel();
    }

    private string? BrowseFolder(string title)
    {
        var dialog = new OpenFolderDialog { Title = title };
        return dialog.ShowDialog(this) == true ? dialog.FolderName : null;
    }
}
