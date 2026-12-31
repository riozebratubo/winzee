// Which way of bringing a window forward works while ANOTHER program's drag
// is over the bar, and leaves that drag alive. Four processes, as in life:
//   source  the window in front, the drag starts in it (DoDragDrop, a file)
//   victim  a window behind it, at the same place; says when it gets the drop
//   bar     topmost, never activated; 400 ms after the drag enters it, brings
//           the victim forward the way named (see Forward)
//   drive   starts the others, moves the real mouse, prints one line a way
// Run by run.ps1, which waits for the user to be idle: it takes the mouse for
// some 4 s a way.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

static class Probe
{
    [DllImport("user32.dll")] static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool BringWindowToTop(IntPtr h);
    [DllImport("user32.dll")] static extern void SwitchToThisWindow(IntPtr h, bool alt);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool AttachThreadInput(uint a, uint b, bool on);
    [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point p);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr h, uint f);
    [DllImport("user32.dll")] static extern int GetSystemMetrics(int i);
    [DllImport("user32.dll", SetLastError = true)] static extern uint SendInput(uint n, INPUT[] i, int size);

    [StructLayout(LayoutKind.Sequential)] struct MOUSEINPUT { public int dx, dy; public uint data, flags, time; public IntPtr extra; }
    [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort vk, scan; public uint flags, time; public IntPtr extra; }
    [StructLayout(LayoutKind.Explicit)] struct U { [FieldOffset(0)] public MOUSEINPUT m; [FieldOffset(0)] public KEYBDINPUT k; }
    [StructLayout(LayoutKind.Sequential)] struct INPUT { public uint type; public U u; }

    static string log;
    static void Say(string s)
    {
        for (int i = 0; i < 20; i++)
            try { File.AppendAllText(log, s + "\n"); return; } catch (IOException) { Thread.Sleep(5); }
    }

    static void Mouse(uint flags, int x, int y)
    {
        var i = new INPUT[1];
        i[0].u.m.flags = flags | 0x8001;   // ABSOLUTE | MOVE, on the primary monitor
        i[0].u.m.dx = (int)((x * 65536L + 32768) / GetSystemMetrics(0));
        i[0].u.m.dy = (int)((y * 65536L + 32768) / GetSystemMetrics(1));
        SendInput(1, i, Marshal.SizeOf(typeof(INPUT)));
    }
    static void Glide(int x0, int y0, int x1, int y1)
    {
        for (int s = 1; s <= 20; s++) { Mouse(0, x0 + (x1 - x0) * s / 20, y0 + (y1 - y0) * s / 20); Thread.Sleep(12); }
    }
    static void Key()
    {
        var i = new INPUT[2];
        i[0].type = i[1].type = 1;
        i[0].u.k.vk = i[1].u.k.vk = 0xE8;   // unassigned: means nothing to anyone
        i[1].u.k.flags = 2;
        SendInput(2, i, Marshal.SizeOf(typeof(INPUT)));
    }

    static void Forward(string way, IntPtr h)
    {
        if (way == "switch") SwitchToThisWindow(h, true);            // what tasks::switch_to does
        else if (way == "key+switch") { Key(); SwitchToThisWindow(h, true); }
        else if (way == "key+set") { Key(); SetForegroundWindow(h); }
        else if (way == "attach")
        {
            uint pid, me = GetCurrentThreadId(), them = GetWindowThreadProcessId(GetForegroundWindow(), out pid);
            bool on = them != me && AttachThreadInput(me, them, true);
            BringWindowToTop(h);
            SetForegroundWindow(h);
            if (on) AttachThreadInput(me, them, false);
        }
    }

    class Bar : Form
    {
        protected override bool ShowWithoutActivation { get { return true; } }
        protected override CreateParams CreateParams
        { get { var c = base.CreateParams; c.ExStyle |= 0x08000000 | 0x80 | 0x8; return c; } }
    }

    static Form Make(Form f, string name, int x, int y, int w, int h, Color c)
    {
        f.Text = "drag-forward-probe " + name;
        f.FormBorderStyle = FormBorderStyle.None;
        f.StartPosition = FormStartPosition.Manual;
        f.Bounds = new Rectangle(x, y, w, h);
        f.BackColor = c;
        f.ShowInTaskbar = false;
        f.Shown += delegate { Say("hwnd " + name + " " + f.Handle.ToInt64()); };
        return f;
    }

    static long Hwnd(string name)
    {
        for (int i = 0; i < 100; i++)
        {
            foreach (var l in Lines())
                if (l.StartsWith("hwnd " + name + " ")) return long.Parse(l.Split(' ')[2]);
            Thread.Sleep(50);
        }
        throw new Exception(name + " did not start");
    }
    static string[] Lines()
    {
        try { return File.Exists(log) ? File.ReadAllLines(log) : new string[0]; } catch (IOException) { return new string[0]; }
    }

    [STAThread]
    static int Main(string[] a)
    {
        SetProcessDPIAware();
        string role = a[0];
        log = a[1];
        if (role == "drive") return Drive(a);
        Form f = null;
        if (role == "source")
        {
            f = Make(new Form(), role, 200, 200, 400, 300, Color.SteelBlue);
            f.MouseDown += delegate
            {
                Say("drag begins");
                var d = new DataObject(DataFormats.FileDrop, new[] { log });
                Say("drag ended " + f.DoDragDrop(d, DragDropEffects.Copy | DragDropEffects.Link));
            };
        }
        else if (role == "victim")
        {
            f = Make(new Form(), role, 200, 200, 400, 300, Color.SeaGreen);
            f.AllowDrop = true;
            f.DragEnter += (s, e) => { e.Effect = DragDropEffects.Copy; };
            f.DragDrop += delegate { Say("victim got the drop"); };
        }
        else
        {
            string way = a[2];
            var victim = new IntPtr(long.Parse(a[3]));
            f = Make(new Bar(), role, 200, 540, 400, 60, Color.DimGray);
            f.AllowDrop = true;
            var t = new System.Windows.Forms.Timer { Interval = 400 };
            f.DragEnter += (s, e) => { Say("bar entered"); e.Effect = DragDropEffects.None; t.Start(); };
            f.DragLeave += delegate { t.Stop(); };
            t.Tick += delegate { t.Stop(); Forward(way, victim); Say("bar asked"); };
        }
        Application.Run(f);
        return 0;
    }

    static Process Start(string args)
    {
        return Process.Start(new ProcessStartInfo(Application.ExecutablePath, args) { UseShellExecute = false });
    }

    static int Drive(string[] a)
    {
        string baseLog = log;
        IntPtr before = GetForegroundWindow();
        Point cursor = Cursor.Position;
        for (int n = 2; n < a.Length; n++)
        {
            string way = a[n];
            log = baseLog + "." + n + ".txt";
            File.Delete(log);
            var ps = new List<Process>();
            bool down = false;
            try
            {
                ps.Add(Start("victim \"" + log + "\""));
                long v = Hwnd("victim");
                ps.Add(Start("source \"" + log + "\""));
                long src = Hwnd("source");
                ps.Add(Start("bar \"" + log + "\" " + way + " " + v));
                Hwnd("bar");
                Thread.Sleep(200);
                // Nothing but the probe's own window is ever pressed on.
                if (GetAncestor(WindowFromPoint(new Point(400, 350)), 2).ToInt64() != src)
                { Console.WriteLine(way + ": the source is covered, skipped"); continue; }
                Mouse(0, 400, 350); Thread.Sleep(60);
                Mouse(2, 400, 350); down = true; Thread.Sleep(150);
                bool srcFront = GetForegroundWindow().ToInt64() == src;
                Glide(400, 350, 400, 570);
                Thread.Sleep(900);
                bool front = GetForegroundWindow().ToInt64() == v;
                bool onTop = GetAncestor(WindowFromPoint(new Point(400, 350)), 2).ToInt64() == v;
                Glide(400, 570, 400, 350);
                Thread.Sleep(150);
                Mouse(4, 400, 350); down = false;
                Thread.Sleep(300);
                string all = string.Join(" | ", Lines());
                Console.WriteLine("{0,-11} source in front first={1}  victim foreground={2}  on top={3}  got drop={4}", way,
                                  srcFront, front, onTop, all.Contains("victim got the drop"));
                Console.WriteLine("            " + all);
            }
            finally
            {
                if (down) Mouse(4, 400, 350);
                foreach (var p in ps) { try { p.Kill(); p.WaitForExit(2000); } catch (InvalidOperationException) { } }
            }
        }
        Cursor.Position = cursor;
        SetForegroundWindow(before);
        return 0;
    }
}
