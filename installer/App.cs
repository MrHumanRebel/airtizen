// The window: Window.xaml plus the state of each TV card.
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.ComponentModel;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Markup;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

[assembly: AssemblyTitle("AirTizen Installer")]
[assembly: AssemblyProduct("AirTizen")]
[assembly: AssemblyVersion("1.1.0.0")]
[assembly: System.Runtime.Versioning.TargetFramework(".NETFramework,Version=v4.6.2")]

namespace AirTizen.Installer
{
    public class TvCard : INotifyPropertyChanged
    {
        public event PropertyChangedEventHandler PropertyChanged;
        public TvInfo Tv;
        public string Log = "";
        string message, problem;

        public TvCard(TvInfo tv) { Tv = tv; }
        void Changed() { if (PropertyChanged != null) PropertyChanged(this, new PropertyChangedEventArgs("")); }

        public bool Busy { get; private set; }
        public int Percent { get; private set; }
        public string Title { get { return Tv.Name; } }
        public string Detail { get { return Tv.Model == "" ? Tv.Ip : Tv.Model + "  ·  " + Tv.Ip; } }
        public bool CanInstall { get { return Tv.State == TvState.Ready && !Busy; } }
        public bool HasLog { get { return problem != null && Log != ""; } }
        public string Action { get { return problem != null ? "Try again" : message != null ? "Reinstall" : "Install"; } }
        public string ActionName { get { return Action + " on " + Title; } }
        public string Mood { get { return problem != null ? "Bad" : Busy ? "" : Tv.State == TvState.Ready ? "Good" : Tv.State == TvState.Off ? "" : "Attention"; } }

        public string Status
        {
            get
            {
                if (message != null) return message;
                if (problem != null) return problem;
                switch (Tv.State)
                {
                    case TvState.Ready: return "Ready";
                    case TvState.Off: return "Waiting for the TV to come back…";
                    case TvState.NeedsRestart: return "Restart the TV to finish turning on Developer mode";
                    case TvState.OtherComputer: return "The TV is set up for another computer";
                    default: return "Turn on Developer mode on the TV";
                }
            }
        }

        public string Steps
        {
            get
            {
                const string restart = "Hold the power button on the remote until the TV turns off and on again.";
                if (Busy || Tv.State == TvState.Ready || Tv.State == TvState.Off) return "";
                if (Tv.State == TvState.NeedsRestart) return restart;
                return "1.  On the TV, open Apps and press 1 2 3 4 5 on the remote.\n2.  Set Developer mode to On and enter this computer's address: " +
                    Tv.LocalIp + "\n3.  " + restart + "\nThis window notices when the TV is ready.";
            }
        }

        public void Update(TvInfo tv)
        {
            if (tv == null) Tv.State = TvState.Off; else Tv = tv;
            Changed();
        }

        public async Task Install(Func<Package> package)
        {
            if (Busy) return;
            Busy = true;
            Percent = 0;
            problem = null;
            message = "Getting the app…";
            Changed();
            var report = new Progress<Tuple<string, int>>(step =>
            {
                if (!Busy || (step.Item1 == message && step.Item2 == Percent)) return;
                message = step.Item1;
                Percent = step.Item2;
                Changed();
            });
            try
            {
                Package installed = null;
                Log = await Task.Run(() => Installer.Install(Tv, installed = package(), (text, percent) => ((IProgress<Tuple<string, int>>)report).Report(Tuple.Create(text, percent))));
                message = installed.Name + " " + installed.Version + " is installed. Open it from Apps on the TV.";
            }
            catch (InstallError e)
            {
                message = null;
                problem = e.Message;
                Log = e.Log;
            }
            Busy = false;
            Changed();
        }
    }

    public class MainWindow
    {
        public readonly Window Window;
        public readonly ObservableCollection<TvCard> Cards = new ObservableCollection<TvCard>();
        readonly Func<IEnumerable<string>> addresses;
        Func<Package> package;
        bool searching;

        T Part<T>(string name) { return (T)Window.FindName(name); }
        static Stream Resource(string name) { return Assembly.GetExecutingAssembly().GetManifestResourceStream(name); }

        [DllImport("dwmapi.dll")]
        static extern int DwmSetWindowAttribute(IntPtr window, int attribute, ref int value, int size);

        public MainWindow(Func<IEnumerable<string>> addresses)
        {
            this.addresses = addresses;
            Window = (Window)XamlReader.Load(Resource("Window.xaml"));
            Part<Image>("Icon").Source = BitmapFrame.Create(Resource("icon.png"), BitmapCreateOptions.None, BitmapCacheOption.OnLoad);
            Part<ItemsControl>("List").ItemsSource = Cards;
            Window.SourceInitialized += (s, e) =>
            {
                var handle = new WindowInteropHelper(Window).Handle;
                int dark = 1, colour = 0x1E1C1C; // a dark title bar in the window's own colour; older Windows ignores it
                DwmSetWindowAttribute(handle, 20, ref dark, 4);
                DwmSetWindowAttribute(handle, 35, ref colour, 4);
            };
            Part<Button>("Search").Click += async (s, e) => await Search();
            Part<Button>("Choose").Click += (s, e) => ChooseFile();
            Part<Button>("Add").Click += async (s, e) => await Add();
            Part<TextBox>("Address").KeyDown += async (s, e) => { if (e.Key == Key.Enter) await Add(); };
            Part<TextBox>("Address").TextChanged += (s, e) => Show("AddressHint", Part<TextBox>("Address").Text == "");
            Part<ItemsControl>("List").AddHandler(Button.ClickEvent, new RoutedEventHandler(async (s, e) =>
            {
                var button = (Button)e.OriginalSource;
                var card = (TvCard)button.DataContext;
                if (button.Name == "CopyLog") Copy(card.Log); else await card.Install(package);
            }));
            Part<DockPanel>("Support").AddHandler(Button.ClickEvent, new RoutedEventHandler((s, e) =>
            {
                var button = (Button)e.OriginalSource;
                if (button.Tag != null) { ShowCoin(button, Copy((string)button.Tag)); return; }
                try { System.Diagnostics.Process.Start("https://buymeacoffee.com/mrhumanrebel"); }
                catch (Win32Exception) { } // no browser
            }));
            Window.Closing += (s, e) =>
            {
                if (Cards.Any(c => c.Busy))
                    e.Cancel = MessageBox.Show(Window, "An install is still running. Close anyway?", Window.Title, MessageBoxButton.YesNo, MessageBoxImage.Warning) == MessageBoxResult.No;
            };
            var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(4) };
            timer.Tick += async (s, e) =>
            {
                timer.Stop();
                await Task.WhenAll(Cards.Where(c => c.Tv.State != TvState.Ready).ToList().Select(Recheck));
                timer.Start();
            };
            timer.Start();
        }

        static async Task Recheck(TvCard card)
        {
            TvInfo tv = null;
            try { tv = await Net.Look(card.Tv.Ip); }
            catch (Exception) { }
            card.Update(tv);
        }

        void Show(string part, bool visible) { Part<UIElement>(part).Visibility = visible ? Visibility.Visible : Visibility.Collapsed; }

        static bool Copy(string text)
        {
            try { Clipboard.SetDataObject(text, true); return true; }
            catch (ExternalException) { return false; } // another program holds the clipboard
        }

        public void ShowCoin(Button coin, bool copied)
        {
            Part<TextBlock>("CoinNote").Text = coin.Uid + (copied ? ": address copied. Send only on this network." : ": send only on this network.");
            Part<TextBox>("CoinAddress").Text = (string)coin.Tag;
            Show("Coin", true);
        }

        public void Use(Func<Package> source, string label)
        {
            package = source;
            Part<TextBlock>("PackageText").Text = label;
        }

        public async Task FindRelease()
        {
            Release release = null;
            Use(() => (release ?? (release = Release.Find())).Download(), "Looking for the latest version…");
            var mine = package;
            var label = "";
            try
            {
                release = await Task.Run(() => Release.Find());
                label = "Version " + release.Version + ", from GitHub";
            }
            catch (InstallError e) { label = e.Message; }
            if (package == mine) Part<TextBlock>("PackageText").Text = label; // unless a file was chosen meanwhile
        }

        void ChooseFile()
        {
            var dialog = new Microsoft.Win32.OpenFileDialog { Filter = "Samsung TV app (*.wgt)|*.wgt" };
            if (dialog.ShowDialog(Window) != true) return;
            try
            {
                var chosen = Package.Parse(File.ReadAllBytes(dialog.FileName));
                Use(() => chosen, chosen.Name + " " + chosen.Version + ", from " + Path.GetFileName(dialog.FileName));
            }
            catch (Exception e) { MessageBox.Show(Window, e.Message, Window.Title, MessageBoxButton.OK, MessageBoxImage.Warning); }
        }

        void Found(TvInfo tv)
        {
            // The same TV can answer on both cable and Wi-Fi.
            var card = Cards.FirstOrDefault(c => c.Tv.Ip == tv.Ip || c.Tv.Id == tv.Id);
            if (card == null)
            {
                Func<TvInfo, string> rank = t => (t.State == TvState.Ready ? "0" : "1") + t.Name; // installable first, then by name
                var place = Cards.TakeWhile(c => string.Compare(rank(c.Tv), rank(tv), StringComparison.CurrentCultureIgnoreCase) <= 0).Count();
                Cards.Insert(place, new TvCard(tv));
            }
            else if (!card.Busy && (card.Tv.State != TvState.Ready || tv.State == TvState.Ready)) card.Update(tv);
            Headline();
        }

        public void Headline()
        {
            Part<TextBlock>("ListTitle").Text = searching ? "Searching for TVs…" : Cards.Count == 0 ? "No TV found" : Cards.Count == 1 ? "1 TV on your network" : Cards.Count + " TVs on your network";
            Part<Button>("Search").IsEnabled = !searching;
            Show("Empty", !searching && Cards.Count == 0);
        }

        public async Task Search()
        {
            if (searching) return;
            searching = true;
            foreach (var card in Cards.Where(c => !c.Busy).ToList()) Cards.Remove(card);
            Headline();
            try { await Net.Scan(await Task.Run(addresses), tv => Window.Dispatcher.Invoke(() => Found(tv))); }
            catch (Exception) { } // no usable network: the empty list says what to check
            searching = false;
            Headline();
        }

        async Task Add()
        {
            var box = Part<TextBox>("Address");
            var note = Part<TextBlock>("AddressNote");
            var ip = Net.Normal(box.Text);
            Show("AddressNote", true);
            note.Text = ip == null ? "An address looks like 192.168.1.40. The TV shows it under Settings, Network, Network Status." : "Looking for a TV at " + ip + "…";
            if (ip == null) return;
            TvInfo tv = null;
            try { tv = await Net.Look(ip); }
            catch (Exception) { }
            if (tv == null) { note.Text = "No TV answered at " + ip + "."; return; }
            Found(tv);
            box.Clear();
            Show("AddressNote", false);
        }
    }

    static class Program
    {
        [STAThread]
        static void Main()
        {
            var app = new Application();
            var main = new MainWindow(Net.Neighbours);
            main.Window.Loaded += async (s, e) => await Task.WhenAll(main.FindRelease(), main.Search());
            app.Run(main.Window);
        }
    }
}
