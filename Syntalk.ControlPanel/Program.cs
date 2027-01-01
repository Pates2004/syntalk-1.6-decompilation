namespace Syntalk.ControlPanel;

internal static class Program
{
    [STAThread]
    private static void Main(string[] args)
    {
        ApplicationConfiguration.Initialize();
        Application.Run(new SettingsForm(Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..")),
            args is ["--pronunciation"]));
    }
}
