using System.Collections.ObjectModel;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace OpenCityBuilder.Launcher;

public partial class MainWindow : Window
{
    public ObservableCollection<GameInstall> Found { get; } = [];

    public MainWindow()
    {
        InitializeComponent();
        DataContext = this;
        Intro.Text = "Open City Builder plays on the files of your own installed copy of the game (the GOG, Steam or disc edition" +
                     (OperatingSystem.IsWindows() ? "" : ", run under Wine or Proton") + "). Pick the folder that holds SimCity_1.dat.";
        Status.Text = "Looking for the game…";
        ShowSaveFolder();
        _ = ScanAsync();
        // dev (window shots): OCB_LAUNCHER_SHOW=autosaves opens the Autosaves window with this one
        if (Environment.GetEnvironmentVariable("OCB_LAUNCHER_SHOW") == "autosaves") Opened += (_, _) => OnAutoSaves(null, new RoutedEventArgs());
    }

    async Task ScanAsync()
    {
        string? saved = LauncherSettings.Load().GameFolder;
        List<GameInstall> installs = await Task.Run(() => GameLocator.FindInstalls());   // file system walk: off the UI thread
        bool savedValid = saved is not null && await Task.Run(() => GameLocator.IsGameFolder(saved));
        if (savedValid && !installs.Any(i => i.Folder == saved)) installs.Insert(0, new GameInstall(saved!, "Chosen before"));
        foreach (GameInstall install in installs) Found.Add(install);
        GameInstall? fontSource = savedValid ? installs.FirstOrDefault(i => i.Folder == saved) : installs.FirstOrDefault();
        if (fontSource is not null) GameFonts.Apply(fontSource.Folder);
        Empty.IsVisible = Found.Count == 0;
        Empty.Text = "No installed copy was found in Steam or in a Wine prefix.\nUse Browse… to pick its folder.";
        Status.Text = saved is not null && !savedValid ? "The folder chosen before is gone or incomplete: " + saved
                    : Found.Count == 0 ? "" : Found.Count == 1 ? "Found one installed copy." : $"Found {Found.Count} installed copies.";
        if (Found.Count > 0) Installs.SelectedIndex = savedValid ? Found.ToList().FindIndex(i => i.Folder == saved) : 0;
        if (Program.Notice is { } notice) Status.Text = notice;
    }

    async void OnSelectionChanged(object? sender, SelectionChangedEventArgs e)
    {
        Play.IsEnabled = Installs.SelectedItem is GameInstall;
        if (Installs.SelectedItem is not GameInstall install) return;
        List<GameLanguage> languages = await Task.Run(() => GameLanguages.Find(install.Folder));   // file system: off the UI thread
        if (!Equals(Installs.SelectedItem, install)) return;   // another copy was picked meanwhile
        string? saved = LauncherSettings.Load().Language;
        showingLanguages = true;
        Languages.ItemsSource = languages;
        Languages.SelectedItem = languages.FirstOrDefault(l => l.SwitchName == saved) ?? languages.FirstOrDefault();   // the game's own choice: English first
        showingLanguages = false;
        LanguageRow.IsVisible = languages.Count > 1;
    }

    bool showingLanguages;   // the list is being filled: not the player's choice

    void OnLanguageChanged(object? sender, SelectionChangedEventArgs e)
    {
        if (showingLanguages || Languages.SelectedItem is not GameLanguage language) return;
        LauncherSettings settings = LauncherSettings.Load();
        settings.Language = language.SwitchName;
        settings.Save();
    }

    async void OnBrowse(object? sender, RoutedEventArgs e)
    {
        IReadOnlyList<IStorageFolder> picked = await StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions
        {
            Title = "Choose the game folder (the one with SimCity_1.dat)",
            AllowMultiple = false,
        });
        if (picked.Count == 0 || picked[0].TryGetLocalPath() is not { } path) return;
        Status.Text = "Checking " + path + "…";
        string? folder = await Task.Run(() => GameLocator.FindGameFolderBelow(path));
        if (folder is null)
        {
            Status.Text = "No game files in " + path + ". Pick the folder that holds SimCity_1.dat and the Apps folder.";
            return;
        }
        GameInstall? install = Found.FirstOrDefault(i => i.Folder == folder);
        if (install is null) { install = new GameInstall(folder, "Chosen folder"); Found.Insert(0, install); }
        Empty.IsVisible = false;
        Installs.SelectedItem = install;
        GameFonts.Apply(folder);
        Status.Text = folder == path ? "" : "Found the game in " + folder;
    }

    bool saveFolderNoticeShown = Program.SaveFolderNoticeShown;   // Play starts anyway once the player has read it

    async void OnPlay(object? sender, RoutedEventArgs e)
    {
        if (Installs.SelectedItem is not GameInstall install) return;
        if (!saveFolderNoticeShown && await Task.Run(() => SaveFolders.MissingCitiesNotice(install.Folder)) is { } missing)   // file system: off the UI thread
        {
            saveFolderNoticeShown = true;
            Status.Text = missing;
            LauncherLog.Write("told the player that the save folder has none of their cities: " + Diagnostics.SaveFolder);
            return;
        }
        try
        {
            LauncherSettings settings = LauncherSettings.Load();
            if (saveFolderNoticeShown) settings.AcceptedSaveFolder = settings.SaveFolder;
            if (settings.GameFolder != install.Folder) LauncherLog.Write("game folder: " + (settings.GameFolder ?? "(none)") + " -> " + install.Folder);
            settings.GameFolder = install.Folder;
            settings.Save();
            DateTime started = DateTime.UtcNow;
            var game = GameStarter.Start(install.Folder, Program.GameArguments);
            Hide();   // out of the game's way while the start is watched
            string? failed = await GameStarter.WatchStartAsync(game, started);
            if (failed is null) { Close(); return; }
            Status.Text = failed;
            Show();
            Activate();
        }
        catch (Exception ex)
        {
            Status.Text = "The game could not start: " + ex.Message;
        }
    }

    async void OnAutoSaves(object? sender, RoutedEventArgs e) => await new AutoSavesWindow(Diagnostics.SaveFolder).ShowDialog(this);

    string? copyFrom;   // the save folder before the last change, while its files may be copied to the new one

    void ShowSaveFolder()
    {
        string? chosen = LauncherSettings.Load().SaveFolder;
        SaveFolderText.Text = chosen ?? Diagnostics.DefaultSaveFolder + " (the default)";
        ToolTip.SetTip(SaveFolderText, "The default save folder: " + Diagnostics.DefaultSaveFolder);
        DefaultSaves.IsEnabled = chosen is not null;
    }

    async void OnChangeSaves(object? sender, RoutedEventArgs e)
    {
        IReadOnlyList<IStorageFolder> picked = await StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions
        {
            Title = "Choose the folder for your regions, cities and plug-ins",
            AllowMultiple = false,
        });
        if (picked.Count == 0 || picked[0].TryGetLocalPath() is not { } path) return;
        SetSaveFolder(Path.TrimEndingDirectorySeparator(path));
    }

    void OnDefaultSaves(object? sender, RoutedEventArgs e) => SetSaveFolder(null);

    void SetSaveFolder(string? folder)
    {
        string before = Diagnostics.SaveFolder;
        LauncherSettings settings = LauncherSettings.Load();
        settings.SaveFolder = folder is null || PathsEqual(folder, Diagnostics.DefaultSaveFolder) ? null : folder;
        settings.Save();
        ShowSaveFolder();
        saveFolderNoticeShown = false;
        string after = Diagnostics.SaveFolder;
        LauncherLog.Write("save folder: " + before + " -> " + after);
        bool offerCopy = !PathsEqual(before, after) && HasCities(before) && !HasCities(after);
        copyFrom = offerCopy ? before : null;
        CopySaves.IsVisible = offerCopy;
        Status.Text = PathsEqual(before, after) ? "" :
            "The game uses " + after + " from its next start." + (offerCopy ? " Your cities are still in " + before + "." : "");
    }

    async void OnCopySaves(object? sender, RoutedEventArgs e)
    {
        if (copyFrom is not { } from) return;
        string to = Diagnostics.SaveFolder;
        CopySaves.IsEnabled = false;
        Status.Text = "Copying from " + from + "…";
        try
        {
            int copied = await Task.Run(() => CopyTree(from, to));   // file copies: off the UI thread
            LauncherLog.Write($"copied {copied} files from {from} to {to}");
            Status.Text = $"Copied {copied} files to {to}. The old folder is unchanged.";
            CopySaves.IsVisible = false;
            copyFrom = null;
        }
        catch (Exception ex) { Status.Text = "The copy stopped: " + ex.Message; }
        finally { CopySaves.IsEnabled = true; }
    }

    static bool HasCities(string folder)
    {
        try { return Directory.Exists(Path.Combine(folder, "Regions")) && Directory.EnumerateFileSystemEntries(Path.Combine(folder, "Regions")).Any(); }
        catch (Exception) { return false; }
    }

    static bool PathsEqual(string a, string b) =>
        string.Equals(Path.TrimEndingDirectorySeparator(Path.GetFullPath(a)), Path.TrimEndingDirectorySeparator(Path.GetFullPath(b)),
                      OperatingSystem.IsLinux() ? StringComparison.Ordinal : StringComparison.OrdinalIgnoreCase);

    /// <summary>Copies every file under <paramref name="from"/> to the same place under <paramref name="to"/>, keeping files that
    /// are already there; returns how many it copied.</summary>
    static int CopyTree(string from, string to)
    {
        int copied = 0;
        foreach (string file in Directory.EnumerateFiles(from, "*", SearchOption.AllDirectories))
        {
            string target = Path.Combine(to, Path.GetRelativePath(from, file));
            if (File.Exists(target)) continue;
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            File.Copy(file, target);
            ++copied;
        }
        return copied;
    }

    void OnQuit(object? sender, RoutedEventArgs e) => Close();

    // The folder the game writes its session logs and crash reports to (the game's own StateDirectoryPath), in the file manager.
    async void OnLogs(object? sender, RoutedEventArgs e)
    {
        string folder = Diagnostics.StateFolder;
        Directory.CreateDirectory(folder);
        if (!await Launcher.LaunchDirectoryInfoAsync(new DirectoryInfo(folder))) Status.Text = "The logs are in " + folder;
    }

    // One zip of the logs, crash reports and configuration log for a bug report, saved where the player picks (the system's
    // save dialog: the desktop portal on Linux).
    async void OnCollect(object? sender, RoutedEventArgs e)
    {
        IStorageFile? file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
        {
            Title = "Save the diagnostics for a bug report",
            SuggestedFileName = "open-city-builder-diagnostics-" + DateTime.Now.ToString("yyyyMMdd-HHmm") + ".zip",
            DefaultExtension = "zip",
            FileTypeChoices = [new FilePickerFileType("Zip archive") { Patterns = ["*.zip"] }],
        });
        if (file?.TryGetLocalPath() is not { } path) return;
        Status.Text = "Collecting…";
        try
        {
            int count = await Task.Run(() => Diagnostics.Collect(path));   // file reads and compression: off the UI thread
            Status.Text = $"Saved {count} files to {path}. Your user name, computer name and home folder are replaced in them; " +
                          "attach the zip to your bug report.";
        }
        catch (Exception ex) { Status.Text = "The diagnostics could not be saved: " + ex.Message; }
    }
}
