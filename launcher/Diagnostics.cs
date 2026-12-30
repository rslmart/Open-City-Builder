using System.IO.Compression;
using System.Runtime.InteropServices;
using System.Text;

namespace OpenCityBuilder.Launcher;

/// <summary>
/// The game's own logs, for the player's bug report: the session logs (logs/session-*.log), the crash reports (Linux and macOS:
/// crash-*.log in the state folder; Windows: crashes\crash-*.log) and the configuration log (&lt;computer name&gt;-config-log.txt in the
/// user data folder). Collect writes them into one zip with the user name, the computer name and the home folder replaced.
/// </summary>
public static class Diagnostics
{
    /// <summary>The folder the game writes its session logs and crash reports to (the game's StateDirectoryPath).</summary>
    public static string StateFolder
    {
        get
        {
            if (OperatingSystem.IsWindows())
                return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Open City Builder");
            string home = Home;
            if (OperatingSystem.IsMacOS()) return Path.Combine(home, "Library", "Logs", "Open City Builder");
            string? state = Environment.GetEnvironmentVariable("XDG_STATE_HOME");
            return Path.Combine(string.IsNullOrEmpty(state) || !Path.IsPathRooted(state) ? Path.Combine(home, ".local", "state") : state, "open-city-builder");
        }
    }

    /// <summary>The game's default save folder (regions, plug-ins, its settings and configuration log), as the game finds it
    /// (app/NativeBoot.cpp DocumentsDirectory + "SimCity 4").</summary>
    public static string DefaultSaveFolder
    {
        get
        {
            if (OperatingSystem.IsWindows())
                return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "SimCity 4");
            if (OperatingSystem.IsMacOS())
                return Path.Combine(Home, "Library", "Application Support", "Open City Builder", "SimCity 4");
            string? data = Environment.GetEnvironmentVariable("XDG_DATA_HOME");
            return Path.Combine(string.IsNullOrEmpty(data) || !Path.IsPathRooted(data) ? Path.Combine(Home, ".local", "share") : data,
                                "open-city-builder", "SimCity 4");
        }
    }

    /// <summary>The save folder the game uses: the player's choice, else the default.</summary>
    public static string SaveFolder => LauncherSettings.Load().SaveFolder is { Length: > 0 } chosen ? chosen : DefaultSaveFolder;

    static string UserDataFolder => SaveFolder;

    static string Home => Environment.GetEnvironmentVariable("HOME") is { Length: > 0 } home
        ? home : Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);

    static IEnumerable<FileInfo> Files(string folder, string pattern)
    {
        try { return new DirectoryInfo(folder).Exists ? new DirectoryInfo(folder).EnumerateFiles(pattern) : []; }
        catch (Exception) { return []; }
    }

    public static IEnumerable<FileInfo> SessionLogs() => Files(Path.Combine(StateFolder, "logs"), "session-*.log");

    public static IEnumerable<FileInfo> CrashReports() =>
        Files(StateFolder, "crash-*.log").Concat(Files(Path.Combine(StateFolder, "crashes"), "crash-*.log"));

    public static FileInfo? NewestCrashReport() => CrashReports().MaxBy(f => f.LastWriteTimeUtc);

    public static FileInfo? NewestSessionLog() => SessionLogs().MaxBy(f => f.LastWriteTimeUtc);

    /// <summary>The last lines of the newest session log written since <paramref name="since"/>, or "" when there is none.</summary>
    public static string SessionTail(DateTime since, int lines)
    {
        FileInfo? log = NewestSessionLog();
        if (log is null || log.LastWriteTimeUtc < since) return "";
        try
        {
            using var stream = new FileStream(log.FullName, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            using var reader = new StreamReader(stream);
            string[] all = reader.ReadToEnd().Split('\n', StringSplitOptions.RemoveEmptyEntries);
            return Redact(string.Join('\n', all.Skip(Math.Max(0, all.Length - lines)).Select(l => l.TrimEnd('\r'))));
        }
        catch (Exception) { return ""; }
    }

    /// <summary>Writes the logs, crash reports, configuration log and a system summary into a zip at <paramref name="zipPath"/>;
    /// returns how many files it holds.</summary>
    public static int Collect(string zipPath)
    {
        var entries = new List<(string Name, FileInfo File)>();
        entries.AddRange(SessionLogs().OrderBy(f => f.Name).Select(f => ("logs/" + f.Name, f)));
        entries.AddRange(CrashReports().OrderBy(f => f.Name).Select(f => ("crashes/" + f.Name, f)));   // the .dmp memory dumps stay out
        if (LauncherLog.File is { Exists: true } launcherLog) entries.Add((launcherLog.Name, launcherLog));
        foreach (FileInfo config in Files(UserDataFolder, "*-config-log.txt")) entries.Add(("config-log.txt", config));

        string temp = zipPath + ".tmp";
        using (var zip = ZipFile.Open(temp, ZipArchiveMode.Create))
        {
            WriteText(zip, "system.txt", SystemSummary());
            foreach ((string name, FileInfo file) in entries)
            {
                string text;
                try
                {
                    using var stream = new FileStream(file.FullName, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                    using var reader = new StreamReader(stream, Encoding.UTF8);
                    text = reader.ReadToEnd();
                }
                catch (Exception e) { text = "(could not be read: " + e.Message + ")"; }
                WriteText(zip, name, text);
            }
        }
        File.Move(temp, zipPath, overwrite: true);
        return entries.Count + 1;
    }

    static void WriteText(ZipArchive zip, string name, string text)
    {
        using var writer = new StreamWriter(zip.CreateEntry(name, CompressionLevel.Optimal).Open(), new UTF8Encoding(false));
        writer.Write(Redact(text));
    }

    static string SystemSummary()
    {
        var text = new StringBuilder();
        text.AppendLine("Open City Builder diagnostics, collected " + DateTime.Now.ToString("yyyy-MM-dd HH:mm"));
        text.AppendLine("launcher " + typeof(Diagnostics).Assembly.GetName().Version);
        text.AppendLine("system: " + RuntimeInformation.OSDescription + " (" + RuntimeInformation.OSArchitecture + ")");
        text.AppendLine("runtime: " + RuntimeInformation.FrameworkDescription);
        text.AppendLine("processors: " + Environment.ProcessorCount);
        foreach (string name in new[] { "XDG_SESSION_TYPE", "XDG_CURRENT_DESKTOP", "WAYLAND_DISPLAY", "DISPLAY", "GAMESCOPE_WAYLAND_DISPLAY", "SteamDeck" })
            if (Environment.GetEnvironmentVariable(name) is { Length: > 0 } value) text.AppendLine(name + "=" + value);
        text.AppendLine("game folder: " + (LauncherSettings.Load().GameFolder ?? "(none chosen)"));
        text.AppendLine("save folder: " + SaveFolder + (LauncherSettings.Load().SaveFolder is null ? " (the default)" : ""));
        text.AppendLine("game: " + GameStarter.GameBinary + (File.Exists(GameStarter.GameBinary) ? "" : " (missing)"));
        return text.ToString();
    }

    /// <summary>The home folder, the user name and the computer name replaced (any case, either slash).</summary>
    public static string Redact(string text)
    {
        var replacements = new List<(string, string)>();
        string home = Home.TrimEnd('/', '\\');
        if (home.Length > 1)
        {
            replacements.Add((home, "<home>"));
            replacements.Add((home.Replace('\\', '/'), "<home>"));
        }
        if (Environment.UserName is { Length: > 1 } user) replacements.Add((user, "<user>"));
        if (Environment.MachineName is { Length: > 1 } machine) replacements.Add((machine, "<computer>"));
        try   // Linux: the configured name can differ from the kernel's (which drops characters a host name may not hold)
        {
            if (OperatingSystem.IsLinux() && File.Exists("/etc/hostname") && File.ReadAllText("/etc/hostname").Trim() is { Length: > 1 } configured)
                replacements.Add((configured, "<computer>"));
        }
        catch (Exception) { }
        // longest first: a computer name or home folder that holds the user name is replaced whole
        foreach ((string from, string to) in replacements.OrderByDescending(r => r.Item1.Length))
            text = text.Replace(from, to, StringComparison.OrdinalIgnoreCase);
        return text;
    }
}
