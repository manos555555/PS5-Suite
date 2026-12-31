using Android.App;
using Android.Content.PM;
using Avalonia;
using Avalonia.Android;

namespace PS5Suite.Android;

[Application]
public class Application : AvaloniaAndroidApplication<App>
{
    public Application(nint javaReference, global::Android.Runtime.JniHandleOwnership transfer)
        : base(javaReference, transfer)
    {
    }

    protected override AppBuilder CustomizeAppBuilder(AppBuilder builder)
    {
        return base.CustomizeAppBuilder(builder)
            .WithInterFont()
            .LogToTrace();
    }
}

[Activity(
    Label = "PS5 Suite",
    Theme = "@style/MyTheme.NoActionBar",
    Icon = "@mipmap/ic_launcher",
    MainLauncher = true,
    LaunchMode = LaunchMode.SingleTop,
    ConfigurationChanges = ConfigChanges.Orientation | ConfigChanges.ScreenSize | ConfigChanges.UiMode | ConfigChanges.ScreenLayout | ConfigChanges.SmallestScreenSize)]
public class MainActivity : AvaloniaMainActivity
{
    // Lets the shared RemoteControllerView rotate the screen to landscape
    // while a controller session is open (guarded by OperatingSystem.IsAndroid).
    public static MainActivity? Instance { get; private set; }

    protected override void OnCreate(global::Android.OS.Bundle? savedInstanceState)
    {
        Instance = this;
        base.OnCreate(savedInstanceState);
    }

    private const int MicrophoneRequest = 4711;
    private System.Threading.Tasks.TaskCompletionSource<bool>? _microphone;

    // "Play together" asks the first time the microphone is switched on.
    public System.Threading.Tasks.Task<bool> AskMicrophoneAsync()
    {
        if (CheckSelfPermission(global::Android.Manifest.Permission.RecordAudio) == Permission.Granted)
            return System.Threading.Tasks.Task.FromResult(true);
        _microphone?.TrySetResult(false);
        _microphone = new(System.Threading.Tasks.TaskCreationOptions.RunContinuationsAsynchronously);
        var asked = _microphone.Task;
        RequestPermissions(new[] { global::Android.Manifest.Permission.RecordAudio! }, MicrophoneRequest);
        return asked;
    }

    public override void OnRequestPermissionsResult(int requestCode, string[] permissions,
        [global::Android.Runtime.GeneratedEnum] Permission[] grantResults)
    {
        base.OnRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == MicrophoneRequest)
            _microphone?.TrySetResult(grantResults.Length > 0 && grantResults[0] == Permission.Granted);
    }

    protected override void OnDestroy()
    {
        if (Instance == this) Instance = null;
        base.OnDestroy();
    }
}
