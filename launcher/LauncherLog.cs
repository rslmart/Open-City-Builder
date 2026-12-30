using System.Globalization;

namespace OpenCityBuilder.Launcher;

/// <summary>What the launcher did, for a bug report: the folders each start of the game used, and every change of them. One file,
/// launcher.log beside the crash reports; the older half goes when it grows past MaxLength.</summary>
public static class LauncherLog
{
    const int MaxLength = 64 * 1024;

    public static FileInfo File => new(Path.Combine(Diagnostics.StateFolder, "launcher.log"));

    public static void Write(string line)
    {
        try
        {
            string path = File.FullName;
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            if (File is { Exists: true, Length: > MaxLength })
            {
                string[] lines = System.IO.File.ReadAllLines(path);
                System.IO.File.WriteAllLines(path, lines.Skip(lines.Length / 2));
            }
            string stamp = DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture);
            System.IO.File.AppendAllText(path, stamp + "  " + line + "\n");
        }
        catch (Exception) { }   // a log that cannot be written never stops the game
    }
}
