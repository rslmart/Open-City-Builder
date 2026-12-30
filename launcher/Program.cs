using Avalonia;

namespace OpenCityBuilder.Launcher;

/// <summary>
/// open-city-builder [--choose-game] [--probe] [--diagnostics ZIP] [--autosaves] [--restore-autosave FILE] [game arguments...]
///   A saved game folder that is still valid starts the game at once; otherwise (or with --choose-game) the window opens.
///   --probe prints the game folders found, one per line (source TAB folder), and exits: 0 = at least one, 1 = none.
///   --diagnostics ZIP writes the logs, crash reports and configuration log into ZIP (Collect Diagnostics, without the window).
///   --autosaves prints the save folder's autosaves, newest first (time TAB region TAB city file TAB path), and exits.
///   --restore-autosave FILE puts that autosave back as its city's save (the Autosaves window's Restore) and exits: 0 = done.
/// Every other argument is passed to the game.
/// </summary>
public static class Program
{
    public static bool ChooseGame { get; private set; }
    public static List<string> GameArguments { get; } = [];
    /// <summary>What the window says first: a crash or a failed start, else null.</summary>
    public static string? Notice { get; private set; }

    /// <summary>Notice is the one about the save folder: the next press of Play starts with it anyway.</summary>
    public static bool SaveFolderNoticeShown { get; private set; }

    [STAThread]
    public static int Main(string[] args)
    {
        if (args.Length == 3 && args[0] == "--convert-font") return GameFonts.ConvertFile(args[1], args[2]) ? 0 : 1;
        if (args.Length == 2 && args[0] == "--diagnostics")
        {
            int count = Diagnostics.Collect(Path.GetFullPath(args[1]));
            Console.WriteLine($"{count} files in {Path.GetFullPath(args[1])}");
            return 0;
        }
        if (args.Length == 1 && args[0] == "--autosaves")
        {
            foreach (AutoSave save in AutoSaves.Find(Diagnostics.SaveFolder))
                Console.WriteLine($"{save.When}\t{save.Region}\t{save.CityFile}{(save.Manual ? " (manual)" : "")}\t{save.Path}");
            return 0;
        }
        if (args.Length == 2 && args[0] == "--restore-autosave")
        {
            string path = Path.GetFullPath(args[1]);
            AutoSave? save = AutoSaves.Find(Diagnostics.SaveFolder).FirstOrDefault(s => Path.GetFullPath(s.Path) == path);
            string? failed = save is null ? "Not an autosave of the save folder: " + path : AutoSaves.Restore(save, Diagnostics.SaveFolder);
            Console.WriteLine(failed ?? "restored " + path);
            return failed is null ? 0 : 1;
        }
        foreach (string arg in args)
        {
            if (arg == "--choose-game") ChooseGame = true;
            else if (arg == "--probe") return Probe();
            else GameArguments.Add(arg);
        }
        // A crash the player has not heard about opens the window instead of starting the game again.
        Notice = GameStarter.UnseenCrashNotice();
        if (Notice is null && !ChooseGame && LauncherSettings.Load().GameFolder is { } last && SaveFolders.MissingCitiesNotice(last) is { } missing)
        {
            Notice = missing;
            SaveFolderNoticeShown = true;
        }
        if (Notice is null && !ChooseGame && LauncherSettings.Load().GameFolder is { } saved && GameLocator.IsGameFolder(saved))
        {
            try
            {
                DateTime started = DateTime.UtcNow;
                Notice = GameStarter.WatchStartAsync(GameStarter.Start(saved, GameArguments), started).GetAwaiter().GetResult();
                if (Notice is null) return 0;
                Console.Error.WriteLine(Notice);
            }
            catch (Exception e) { Notice = "The game could not start: " + e.Message; }
        }
        return BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    static int Probe()
    {
        List<GameInstall> installs = GameLocator.FindInstalls();
        foreach (GameInstall install in installs) Console.WriteLine(install.Source + "\t" + install.Folder);
        return installs.Count > 0 ? 0 : 1;
    }

    // The game's app id (its Wayland app_id / X11 WM_CLASS): the launcher's window shares the desktop entry and its icon.
    public const string AppId = "io.github.codingncaffeine.OpenCityBuilder";

    public static AppBuilder BuildAvaloniaApp() =>
        AppBuilder.Configure<App>().UsePlatformDetect().WithInterFont().With(new X11PlatformOptions { WmClass = AppId }).LogToTrace();
}
