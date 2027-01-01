using System;
using System.IO;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;

namespace PS5Suite
{
    public partial class App : Application
    {
        private static readonly string LogFilePath = Path.Combine(
            OperatingSystem.IsMacOS() ? Environment.CurrentDirectory : AppDomain.CurrentDomain.BaseDirectory,
            $"ps5suite_{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.log");

        private static readonly object _logLock = new object();

        public override void Initialize()
        {
            AvaloniaXamlLoader.Load(this);
            LogToFile("=== Application Started ===");
            if (OperatingSystem.IsMacOS())
                LogToFile(ChiakiStreamSession.EngineAvailable
                    ? $"Remote Play engine initialized: {ChiakiStreamSession.EnginePath}"
                    : "Remote Play engine unavailable");
        }

        public override void OnFrameworkInitializationCompleted()
        {
            if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            {
                var main = new DesktopWindow();
                desktop.MainWindow = main;
#if !ANDROID
                if (OperatingSystem.IsMacOS() && Array.IndexOf(Environment.GetCommandLineArgs(), "--controls") >= 0)
                    main.Opened += (_, _) => Avalonia.Threading.Dispatcher.UIThread.Post(
                        () => _ = new RemoteControlsWindow().ShowDialog(main));
#endif
                // friends are told, and the router's port forward is taken back
                desktop.ShutdownRequested += (_, _) => PlayHost.Current?.Dispose();
            }
            else if (ApplicationLifetime is ISingleViewApplicationLifetime singleView)
            {
                // Android/iOS single-view lifetime: the shared MainWindow is a
                // plain UserControl, so it hosts directly without any Window.
                singleView.MainView = new MainWindow();
            }

            base.OnFrameworkInitializationCompleted();
        }

        public static void LogToFile(string message)
        {
            try
            {
                lock (_logLock)
                {
                    string timestamp = DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff");
                    File.AppendAllText(LogFilePath, $"[{timestamp}] {message}\n");
                }
            }
            catch { /* Ignore logging errors */ }
        }
    }
}
