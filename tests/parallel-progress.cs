public static partial class Wcx {
    sealed class Meter {
        public long bytes, last, gap, changes, named;
        public readonly System.Diagnostics.Stopwatch clock = System.Diagnostics.Stopwatch.StartNew();
        public int Report(IntPtr name, int size) {
            if (name != IntPtr.Zero) named++;
            if (size > 0) {
                long now = clock.ElapsedMilliseconds;
                gap = Math.Max(gap, now-last);
                last = now;
                bytes += size;
                changes++;
            }
            return 1;
        }
    }

    public static void Stress(string root, int chunks) {
        const int jobs = 6, files = 16, mib = 1024*1024;
        long expected = (long)files*mib*chunks;
        if (new System.IO.DriveInfo(System.IO.Path.GetPathRoot(root)).AvailableFreeSpace < expected*(2*jobs+2))
            throw new Exception("Insufficient space for stress fixture");
        string[] names = new string[files];
        byte[][] hashes = new byte[files][];
        using (var sha = System.Security.Cryptography.SHA256.Create()) {
            for (int i=0; i<files; ++i) {
                names[i] = "file-"+i+".bin";
                byte[] block = new byte[mib];
                new Random(84+i).NextBytes(block);
                string source = System.IO.Path.Combine(root,names[i]);
                using (var f = System.IO.File.Create(source))
                    for (int j=0; j<chunks; ++j) f.Write(block,0,block.Length);
                using (var f = System.IO.File.OpenRead(source)) hashes[i] = sha.ComputeHash(f);
            }
        }
        foreach (bool pack in new bool[]{true,false}) {
            var threads = new System.Threading.Thread[jobs];
            var errors = new Exception[jobs];
            using (var gate = new System.Threading.Barrier(jobs)) {
                for (int i=0; i<jobs; i++) {
                    int id=i;
                    threads[i] = new System.Threading.Thread(delegate() {
                        try {
                            string archive = System.IO.Path.Combine(root,id+".zpaq");
                            string output = System.IO.Path.Combine(root,"out"+id);
                            System.IO.Directory.CreateDirectory(output);
                            gate.SignalAndWait();
                            var meter = new Meter();
                            Progress callback = meter.Report;
                            long beforeClose = -1;
                            if (pack) {
                                SetProcessDataProcW(new IntPtr(-1),callback);
                                int result=PackFilesW(archive,null,root,string.Join("\0",names)+"\0\0",2);
                                if (result!=0) throw new Exception("Pack "+result);
                            } else {
                                var data=new OpenData {archive=archive,mode=1};
                                IntPtr h=OpenArchiveW(ref data);
                                if (h==IntPtr.Zero) throw new Exception("Open "+data.result);
                                IntPtr header=Marshal.AllocHGlobal(8192);
                                try {
                                    SetProcessDataProcW(h,callback);
                                    int code,count=0;
                                    while ((code=ReadHeaderExW(h,header))==0) {
                                        string name=Marshal.PtrToStringUni(IntPtr.Add(header,2048));
                                        if (Array.IndexOf(names,name)<0 || ProcessFileW(h,2,null,System.IO.Path.Combine(output,name))!=0)
                                            throw new Exception("Entry "+name);
                                        count++;
                                    }
                                    if (count!=files || code!=10) throw new Exception("Enumeration "+count+"/"+code);
                                    beforeClose=meter.bytes;
                                } finally {
                                    Marshal.FreeHGlobal(header);
                                    if (CloseArchive(h)!=0) throw new Exception("Close");
                                }
                            }
                            GC.KeepAlive(callback);
                            Console.WriteLine("{0} job={1} bytes={2} callbacksWithBytes={3} maxGapMs={4} tailMs={5} beforeCloseBytes={6} named={7}",
                                pack?"pack":"extract",id,meter.bytes,meter.changes,meter.gap,meter.clock.ElapsedMilliseconds-meter.last,beforeClose,meter.named);
                            if (meter.bytes!=expected || meter.changes<2) throw new Exception("Progress mismatch");
                            if (!pack) using (var sha=System.Security.Cryptography.SHA256.Create())
                                for (int n=0;n<files;n++) using (var f=System.IO.File.OpenRead(System.IO.Path.Combine(output,names[n])))
                                    if (!System.Collections.StructuralComparisons.StructuralEqualityComparer.Equals(hashes[n],sha.ComputeHash(f)))
                                        throw new Exception("Hash mismatch "+names[n]);
                        } catch(Exception ex) {errors[id]=ex;}
                    });
                    threads[i].Start();
                }
                foreach (var t in threads) t.Join();
            }
            foreach (var e in errors) if (e!=null) throw e;
        }
        Console.WriteLine("PASS six concurrent jobs per phase, 96 extracted files verified");
    }
}
