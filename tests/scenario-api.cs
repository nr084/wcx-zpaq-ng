public static partial class Wcx {
    [DllImport("kernel32")] static extern uint GetCurrentThreadId();
    [DllImport("user32")] static extern bool EnumThreadWindows(uint id, EnumWindow callback, IntPtr context);
    delegate bool EnumWindow(IntPtr window, IntPtr context);
    [DllImport("user32")] static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32", CharSet=CharSet.Unicode)] static extern bool SetDlgItemText(IntPtr window, int id, string text);
    [DllImport("user32")] static extern bool PostMessage(IntPtr window, int message, IntPtr wparam, IntPtr lparam);

    // Drive only the native password dialog belonging to this WCX test thread.
    public static System.Threading.Tasks.Task EnterTestPassword(string password) {
        uint thread = GetCurrentThreadId();
        return System.Threading.Tasks.Task.Run(delegate {
            var deadline = System.Diagnostics.Stopwatch.StartNew();
            bool done = false;
            while (!done && deadline.ElapsedMilliseconds < 30000) {
                EnumThreadWindows(thread, delegate(IntPtr window, IntPtr context) {
                    if (GetDlgItem(window,1003) == IntPtr.Zero || GetDlgItem(window,1005) == IntPtr.Zero)
                        return true;
                    if (password==null) {PostMessage(window,0x111,new IntPtr(2),IntPtr.Zero); done=true; return false;}
                    SetDlgItemText(window,1003,password);
                    SetDlgItemText(window,1005,password);
                    PostMessage(window,0x111,new IntPtr(1),IntPtr.Zero);
                    done = true;
                    return false;
                },IntPtr.Zero);
                System.Threading.Thread.Sleep(15);
            }
            if (!done) throw new TimeoutException("WCX password prompt");
        });
    }

    public static readonly System.Threading.ManualResetEventSlim packing = new System.Threading.ManualResetEventSlim();
    public static readonly System.Threading.ManualResetEventSlim extracting = new System.Threading.ManualResetEventSlim();
    public static Progress extractProgress = delegate { extracting.Set(); return 1; };
    public static System.Threading.Tasks.Task<int> CancelWhileExtracting(string archive, string source, string file) {
        return System.Threading.Tasks.Task.Run(delegate {
            Progress stop = delegate(IntPtr label, int percent) {
                if (percent == 0) return 1;
                packing.Set();
                if (!extracting.Wait(15000)) throw new TimeoutException("Extraction callback");
                return 0;
            };
            SetProcessDataProcW(new IntPtr(-1),stop);
            int result = PackFilesW(archive,null,source,file+"\0\0",2);
            GC.KeepAlive(stop);
            return result;
        });
    }
    [DllImport("kernel32",CharSet=CharSet.Unicode,SetLastError=true)]
    static extern bool CreateDirectoryW(string path, IntPtr security);
    [DllImport("kernel32",CharSet=CharSet.Unicode,SetLastError=true)]
    static extern Microsoft.Win32.SafeHandles.SafeFileHandle CreateFileW(string path, uint access, uint share, IntPtr security, uint mode, uint attributes, IntPtr template);
    [DllImport("kernel32",CharSet=CharSet.Unicode)] static extern bool DeleteFileW(string path);
    [DllImport("kernel32",CharSet=CharSet.Unicode)] static extern bool RemoveDirectoryW(string path);
    public static void CheckLongPath(string folder) {
        string prefix = @"\\?\" + folder;
        var dirs = new System.Collections.Generic.List<string>();
        string relative = "";
        for(int i=0;i<5;i++) {
            if(i>0) relative += "\\";
            relative += new string((char)(0x4e00+i),68);
            string dir = prefix + "\\" + relative;
            if(!CreateDirectoryW(dir,IntPtr.Zero)) throw new System.ComponentModel.Win32Exception();
            dirs.Add(dir);
        }
        relative += "\\sample.txt";
        string full = prefix + "\\" + relative;
        string archive = folder+"\\long.zpaq";
        try {
            using(var h=CreateFileW(full,0x40000000,0,IntPtr.Zero,2,128,IntPtr.Zero))
            using(var s=new System.IO.FileStream(h,System.IO.FileAccess.Write)) s.WriteByte(84);
            if(PackFilesW(archive,null,folder,relative+"\0\0",2)!=0) throw new Exception("Long path pack");
            if(!DeleteFileW(full)) throw new System.ComponentModel.Win32Exception();
            var data = new OpenData {archive=archive,mode=1};
            IntPtr handle=OpenArchiveW(ref data);
            if(handle==IntPtr.Zero) throw new Exception("Long path open");
            IntPtr header=Marshal.AllocHGlobal(8192);
            try {
                SetProcessDataProcW(handle,progress);
                bool found=false;
                int status;
                while((status=ReadHeaderExW(handle,header))==0) {
                    string name=Marshal.PtrToStringUni(IntPtr.Add(header,2048));
                    bool match=String.Equals(name,relative,StringComparison.Ordinal);
                    if(ProcessFileW(handle,match?2:0,null,match?folder+"\\"+relative:null)!=0) throw new Exception("Long path extraction");
                    found |= match;
                }
                if(status!=10 || !found) throw new Exception("Long path header mismatch");
            } finally { Marshal.FreeHGlobal(header); if(CloseArchive(handle)!=0) throw new Exception("Long path close"); }
            using(var h=CreateFileW(full,0x80000000,1,IntPtr.Zero,3,128,IntPtr.Zero))
            using(var s=new System.IO.FileStream(h,System.IO.FileAccess.Read)) {
                if(s.Length!=1 || s.ReadByte()!=84) throw new Exception("Long path contents");
            }
        } finally {
            DeleteFileW(full);
            dirs.Reverse();
            foreach(string d in dirs) RemoveDirectoryW(d);
        }
    }    [DllImport("user32",CharSet=CharSet.Unicode)]
    static extern uint GetDlgItemTextW(IntPtr window,int id,System.Text.StringBuilder text,int length);
    [DllImport("user32", CharSet=CharSet.Unicode)]
    static extern IntPtr SendMessageW(IntPtr window, int message, IntPtr wp, IntPtr lp);
    [DllImport("user32",CharSet=CharSet.Unicode)]
    static extern int GetWindowTextW(IntPtr window,System.Text.StringBuilder title,int size);
    [DllImport("user32")] static extern bool IsWindowEnabled(IntPtr window);
    [DllImport("user32",CharSet=CharSet.Unicode)] static extern IntPtr FindWindowExW(IntPtr parent,IntPtr after,string cls,string title);
    [DllImport("user32")] static extern uint GetWindowThreadProcessId(IntPtr window,out uint process);
    static IntPtr FindTestDialog(uint thread,string title) {
        IntPtr window=IntPtr.Zero;
        while ((window=FindWindowExW(IntPtr.Zero,window,"#32770",title))!=IntPtr.Zero) {
            uint process;
            if(GetWindowThreadProcessId(window,out process)==thread) return window;
        }
        return IntPtr.Zero;
    }
    public static void ChooseEncoder(IntPtr module, int engine, int level, bool expectError, string expectedTip = null) {
        uint thread = GetCurrentThreadId();
        bool changed = false, savedError = false, valid = false;
        string unexpected = null;
        using (var finished = new System.Threading.ManualResetEvent(false)) {
            var observer = System.Threading.Tasks.Task.Run(delegate {
                var elapsed = System.Diagnostics.Stopwatch.StartNew();
                while (!finished.WaitOne(10)) {
                    var error=FindTestDialog(thread,"ZPAQ-ng: cannot save profile");
                    if(error!=IntPtr.Zero) {
                        savedError=true;
                        PostMessage(error,0x111,new IntPtr(1),IntPtr.Zero);
                        continue;
                    }
                    EnumThreadWindows(thread, delegate(IntPtr w,IntPtr ignored) {
                        var combo=GetDlgItem(w,1808);
                        if(combo==IntPtr.Zero || !IsWindowEnabled(w)) return true;
                        if (!changed) {
                            var levels=GetDlgItem(w,1112);
                            SendMessageW(combo,0x14e,new IntPtr(engine),IntPtr.Zero);
                            SendMessageW(w,0x111,new IntPtr(65536+1808),combo);
                            valid=SendMessageW(levels,0x146,IntPtr.Zero,IntPtr.Zero).ToInt32()==6+engine;
                            valid &= SendMessageW(levels,0x14e,new IntPtr(level),IntPtr.Zero).ToInt32()==level;
                            if (!String.IsNullOrEmpty(expectedTip)) {
                                IntPtr info=Marshal.AllocHGlobal(256);
                                try {
                                    Marshal.Copy(new byte[256],0,info,256);
                                    Marshal.WriteIntPtr(info,IntPtr.Size,levels);
                                    Marshal.WriteInt32(info,2*IntPtr.Size,-530); // TTN_GETDISPINFOW
                                    SendMessageW(w,0x4e,IntPtr.Zero,info);
                                    IntPtr tip=Marshal.ReadIntPtr(info,3*IntPtr.Size);
                                    string message=tip==IntPtr.Zero ? "" : Marshal.PtrToStringUni(tip);
                                    valid &= message.Length>0 && message.Contains(expectedTip)==(engine==1);
                                } finally {Marshal.FreeHGlobal(info);}
                            }
                            changed=true;
                            PostMessage(w,0x111,new IntPtr(valid ? 1 : 2),IntPtr.Zero);
                        } else if(combo!=IntPtr.Zero && savedError) {
                            PostMessage(w,0x111,new IntPtr(2),IntPtr.Zero);
                        } else if(elapsed.ElapsedMilliseconds>15000) {
                            unexpected="settings timeout";
                            PostMessage(w,0x10,IntPtr.Zero,IntPtr.Zero);
                        }
                        return true;
                    },IntPtr.Zero);
                }
            });
            try {ConfigurePacker(IntPtr.Zero,module);}
            finally {finished.Set();observer.Wait();}
        }
        if(!valid || savedError!=expectError || unexpected!=null)
            throw new Exception("Encoder selection "+engine+"/"+level+" failed: savedError="+savedError+", window="+unexpected);
    }
    [DllImport("user32")] static extern IntPtr GetWindowDpiAwarenessContext(IntPtr window);
    [DllImport("user32")] static extern IntPtr GetThreadDpiAwarenessContext();
    [DllImport("user32")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
    [DllImport("user32")] static extern bool AreDpiAwarenessContextsEqual(IntPtr left,IntPtr right);
    [DllImport("user32")] static extern uint GetDpiForWindow(IntPtr window);
    public static long[] MeasurePack(string archive,string folder,string file) {
        var process=System.Diagnostics.Process.GetCurrentProcess();
        process.Refresh();
        long baseline=process.PrivateMemorySize64, peak=baseline;
        using(var stop=new System.Threading.ManualResetEvent(false)) {
            var sampler=new System.Threading.Thread(delegate() {
                do {process.Refresh();peak=Math.Max(peak,process.PrivateMemorySize64);} while(!stop.WaitOne(5));
            });
            sampler.Start();
            int result;
            var clock=System.Diagnostics.Stopwatch.StartNew();
            try {result=PackFilesW(archive,null,folder,file+"\0\0",2);}
            finally {clock.Stop();stop.Set();sampler.Join();process.Dispose();}
            if(result!=0) throw new Exception("Pack error "+result);
            return new long[]{baseline,peak,clock.ElapsedMilliseconds};
        }
    }
    public static void WriteRecords(string path) {
        var rng=new Random(84);
        var bytes=new byte[1048576];
        using(var stream=System.IO.File.Create(path)) for(int i=0;i<8;i++) {
            rng.NextBytes(bytes);
            for(int j=0;j<bytes.Length;j+=16) Array.Clear(bytes,j,8);
            stream.Write(bytes,0,bytes.Length);
        }
    }
    public static void CheckAbout(IntPtr module) {
        uint thread=GetCurrentThreadId();
        string metadata=null, homepage=null, heading=null, version=null;
        bool requested=false, settingsPm=false, aboutPm=false;
        uint monitorDpi=0;
        var observer=System.Threading.Tasks.Task.Run(delegate {
            var clock=System.Diagnostics.Stopwatch.StartNew();
            while(clock.ElapsedMilliseconds<15000) {
                bool closed=false;
                EnumThreadWindows(thread,delegate(IntPtr window,IntPtr context) {
                    if(GetDlgItem(window,1803)!=IntPtr.Zero) {
                        var text=new System.Text.StringBuilder(256);
                        aboutPm=AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(window),new IntPtr(-4));
                        GetDlgItemTextW(window,1802,text,text.Capacity); metadata=text.ToString();
                        GetDlgItemTextW(window,1803,text,text.Capacity); homepage=text.ToString();
                        GetDlgItemTextW(window,1804,text,text.Capacity); heading=text.ToString();
                        GetDlgItemTextW(window,1805,text,text.Capacity); version=text.ToString();
                        PostMessage(window,0x111,new IntPtr(1),IntPtr.Zero);
                    } else if(GetDlgItem(window,1800)!=IntPtr.Zero) {
                        settingsPm=AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(window),new IntPtr(-4));
                        monitorDpi=GetDpiForWindow(window);
                        if(!requested) {requested=true; PostMessage(window,0x111,new IntPtr(1800),IntPtr.Zero);}
                        else if(metadata!=null || clock.ElapsedMilliseconds>12000) {
                            PostMessage(window,0x111,new IntPtr(2),IntPtr.Zero); closed=true;
                        }
                    }
                    return true;
                },IntPtr.Zero);
                if(closed) return;
                System.Threading.Thread.Sleep(20);
            }
        });
        IntPtr previous=SetThreadDpiAwarenessContext(new IntPtr(-1));
        try {
            ConfigurePacker(IntPtr.Zero,module);
            observer.Wait();
            if(!settingsPm || !aboutPm || monitorDpi==0 || !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(),new IntPtr(-1)))
                throw new Exception("DPI awareness or host context mismatch");
            Console.WriteLine("PASS settings and About Per-Monitor V2, actual DPI="+monitorDpi+", host restored");
        } finally {SetThreadDpiAwarenessContext(previous);}
        if(metadata==null || !System.Text.RegularExpressions.Regex.IsMatch(metadata,@"^Clang \d+\.\d+\.\d+ +/ +\d{4}-\d{2}-\d{2} UTC +/ +"+(IntPtr.Size==8?"x64":"x86")+"$") ||
           homepage!="ZPAQ-ng Web" || heading!="ZPAQ-ng" || version!="2.13")
            throw new Exception("About dialog metadata mismatch: "+metadata);
    }
    public static void CheckProfile(IntPtr module,string expected,string updated,string[] captions) {
        uint thread=GetCurrentThreadId();
        string observed=null; bool labelsOK=true;
        var observer=System.Threading.Tasks.Task.Run(delegate {
            var clock=System.Diagnostics.Stopwatch.StartNew();
            while(observed==null && clock.ElapsedMilliseconds<20000) {
                EnumThreadWindows(thread,delegate(IntPtr window,IntPtr context) {
                    if(GetDlgItem(window,1129)==IntPtr.Zero) return true;
                    var text=new System.Text.StringBuilder(512);
                    GetDlgItemTextW(window,1129,text,text.Capacity);
                    observed=text.ToString();
                    int[] ids={1110,1124,1140};
                    for(int i=0;i<ids.Length;i++) {
                        GetDlgItemTextW(window,ids[i],text,text.Capacity);
                        if(text.ToString()!=captions[i]) labelsOK=false;
                    }
                    SetDlgItemText(window,1129,updated);
                    PostMessage(window,0x111,new IntPtr(1),IntPtr.Zero);
                    return false;
                },IntPtr.Zero);
                System.Threading.Thread.Sleep(10);
            }
        });
        ConfigurePacker(IntPtr.Zero,module);
        observer.Wait();
        if(!labelsOK) throw new Exception("Localized group labels differ");
        if(observed!=expected) throw new Exception("Displayed INI value differs: "+observed);
    }

    delegate IntPtr DialogProc(IntPtr window,uint message,IntPtr wp,IntPtr lp);
    [StructLayout(LayoutKind.Sequential)] struct Rect {public int left,top,right,bottom;}
    [DllImport("kernel32")] static extern IntPtr FindResourceW(IntPtr module,IntPtr id,IntPtr type);
    [DllImport("kernel32")] static extern IntPtr LoadResource(IntPtr module,IntPtr resource);
    [DllImport("kernel32")] static extern IntPtr LockResource(IntPtr resource);
    [DllImport("kernel32")] static extern uint SizeofResource(IntPtr module,IntPtr resource);
    [DllImport("user32")] static extern IntPtr CreateDialogIndirectParamW(IntPtr module,IntPtr template,IntPtr parent,DialogProc proc,IntPtr arg);
    [DllImport("user32")] static extern bool DestroyWindow(IntPtr window);
    [DllImport("user32")] static extern bool GetClientRect(IntPtr window,out Rect bounds);
    [DllImport("user32")] static extern bool GetWindowRect(IntPtr window,out Rect bounds);
    [DllImport("user32")] static extern int MapWindowPoints(IntPtr from,IntPtr to,ref Rect rect,uint count);
    [DllImport("user32")] static extern bool EnumChildWindows(IntPtr window,EnumWindow callback,IntPtr arg);
    static int SkipResourceString(byte[] data,int at) {
        if(BitConverter.ToUInt16(data,at)==65535) return at+4;
        while(BitConverter.ToUInt16(data,at)!=0) at+=2;
        return at+2;
    }
    [DllImport("user32")] static extern IntPtr GetNextDlgTabItem(IntPtr window, IntPtr current, bool previous);
    [DllImport("user32")] static extern int GetDlgCtrlID(IntPtr child);
    public static void CheckDialogLayouts(IntPtr module) {
        DialogProc proc=delegate {return IntPtr.Zero;};
        foreach(int id in new int[]{101,102,103,104,110,111,112,113})
        foreach(int scale in new int[]{100,125,150,200}) {
            IntPtr res=FindResourceW(module,new IntPtr(id),new IntPtr(5));
            if(res==IntPtr.Zero) throw new Exception("Missing dialog "+id);
            byte[] data=new byte[SizeofResource(module,res)];
            Marshal.Copy(LockResource(LoadResource(module,res)),data,0,data.Length);
            int font=SkipResourceString(data,SkipResourceString(data,SkipResourceString(data,26)));
            int size=BitConverter.ToUInt16(data,font);
            Array.Copy(BitConverter.GetBytes((ushort)((size*scale+50)/100)),0,data,font,2);
            // Exercise the dialog manager's font-based layout without changing desktop DPI.
            Array.Copy(BitConverter.GetBytes(BitConverter.ToUInt32(data,12)&~0x10000000u),0,data,12,4);
            var pinned=GCHandle.Alloc(data,GCHandleType.Pinned);
            IntPtr window=IntPtr.Zero;
            try {
                window=CreateDialogIndirectParamW(module,pinned.AddrOfPinnedObject(),IntPtr.Zero,proc,IntPtr.Zero);
                if(window==IntPtr.Zero) throw new Exception("Cannot instantiate dialog "+id);
                var visited = new System.Collections.Generic.HashSet<int>();
                IntPtr first = GetNextDlgTabItem(window,IntPtr.Zero,false);
                if (first == IntPtr.Zero) throw new Exception("No keyboard focus target");
                IntPtr current=first;
                do {
                    if (!visited.Add(GetDlgCtrlID(current))) throw new Exception("Duplicate tab stop");
                    current=GetNextDlgTabItem(window,current,false);
                } while (current!=first && current!=IntPtr.Zero);
                if (!visited.Contains(1) || !visited.Contains(2)) throw new Exception("OK or Cancel unreachable");
                int firstId=GetDlgCtrlID(first);
                if (firstId!=1112 && firstId!=1003) throw new Exception("Unexpected initial tab target "+firstId);
                Rect client;
                GetClientRect(window,out client);
                bool clipped=false;
                EnumChildWindows(window,delegate(IntPtr child,IntPtr context) {
                    Rect r; GetWindowRect(child,out r); MapWindowPoints(IntPtr.Zero,window,ref r,2);
                    if(r.left<0 || r.top<0 || r.right>client.right+1 || r.bottom>client.bottom+1) clipped=true;
                    return true;
                },IntPtr.Zero);
                if(clipped) throw new Exception("Control outside dialog "+id+" at "+scale+"%");
            } finally { if(window!=IntPtr.Zero) DestroyWindow(window); pinned.Free(); }
        }
        GC.KeepAlive(proc);
    }}
