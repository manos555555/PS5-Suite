using System;
using System.IO;
using Avalonia;

namespace PS5Suite;

class Program
{
    [STAThread]
    public static void Main(string[] args)
    {
        if (OperatingSystem.IsMacOS())
        {
            // Finder launches with / as the working directory. Keep all relative
            // settings, downloads and backups in a writable per-user directory.
            string data = Path.Combine(Environment.GetFolderPath(
                Environment.SpecialFolder.LocalApplicationData), "PS5Suite");
            Directory.CreateDirectory(data);
            Directory.SetCurrentDirectory(data);
        }
        BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    public static AppBuilder BuildAvaloniaApp()
        => AppBuilder.Configure<App>()
            .UsePlatformDetect()
            .WithInterFont()
            .LogToTrace();
}
