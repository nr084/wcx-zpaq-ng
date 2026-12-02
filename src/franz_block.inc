// Adapted from zpaqfranz 66.1, commit 43c45b9. See package/NOTICE.txt.
void compressFranzBlock(StringBuffer* in, Writer* out, const char* method_,
                   const char* filename, const char* comment, bool dosha1, void (*checkpoint)(void*), void* context) {
  assert(in);
  assert(out);
  assert(method_);
  assert(method_[0]);
  std::string method=method_;
  const unsigned n=in->size();  // input size
  const int arg0=MAX(lg(n+4095)-20, 0);  // block size
  assert((1u<<(arg0+20))>=n+4096);
  // Get type from method "LB,R,t" where L is level 0..5, B is block
  // size 0..11, R is redundancy 0..255, t = 0..3 = binary, text, exe, both.
  unsigned type=0;
  if (isdigit(method[0])) {
    int commas=0, arg[4]={0};
    for (int i=1; i<int(method.size()) && commas<4; ++i) {
      if (method[i]==',' || method[i]=='.') ++commas;
      else if (isdigit(method[i])) arg[commas]=arg[commas]*10+method[i]-'0';
    }
    if (commas==0) type=512;
    else type=arg[1]*4+arg[2];
  }
  // Get hash of input
  libzpaq::SHA1 sha1;
  const char* sha1ptr=0;
#ifdef DEBUG
  if (true) {
#else
  if (dosha1) {
#endif // corresponds to #ifdef (#ifdef DEBUG)
    for (unsigned off=0; off<n;) {
      const unsigned chunk=MIN(n-off, 65536u);
      if (checkpoint) checkpoint(context);
      sha1.write(in->c_str()+off, chunk);
      off+=chunk;
    }
    sha1ptr=sha1.result();
  }
// The WCX compression profile supports standard ZPAQ methods 0 through 6.
  // Expand default methods
  if (isdigit(method[0])) {
    const int level=method[0]-'0';
    assert(level>=0 && level<=9);
    // build models
    const int doe8=(type&2)*2;
    method="x"+itos(arg0);
    std::string htsz=","+itos(19+arg0+(arg0<=6));  // lz77 hash table size
    std::string sasz=","+itos(21+arg0);            // lz77 suffix array size
    // store uncompressed
    if (level==0)
      method="0"+itos(arg0)+",0";
    // LZ77, no model. Store if hard to compress
    else if (level==1) {
      if (type<40) method+=",0";
      else {
        method+=","+itos(1+doe8)+",";
        if      (type<80)  method+="4,0,1,15";
        else if (type<128) method+="4,0,2,16";
        else if (type<256) method+="4,0,2"+htsz;
        else if (type<960) method+="5,0,3"+htsz;
        else               method+="6,0,3"+htsz;
      }
    }
    // LZ77 with longer search
    else if (level==2) {
      if (type<32) method+=",0";
      else {
        method+=","+itos(1+doe8)+",";
        if (type<64) method+="4,0,3"+htsz;
        else method+="4,0,7"+sasz+",1";
      }
    }
    // LZ77 with CM depending on redundancy
    else if (level==3) {
      if (type<20)  // store if not compressible
        method+=",0";
      else if (type<48)  // fast LZ77 if barely compressible
        method+=","+itos(1+doe8)+",4,0,3"+htsz;
      else if (type>=640 || (type&1))  // BWT if text or highly compressible
        method+=","+itos(3+doe8)+"ci1";
      else  // LZ77 with O0-1 compression of up to 12 literals
        method+=","+itos(2+doe8)+",12,0,7"+sasz+",1c0,0,511i2";
    }
    // LZ77+CM, fast CM, or BWT depending on type.
    // Level 6 (65.5d, the "m4.5") is level 4 with three more contexts in the
    // CM branch: c0,2,0,255 c0,3,0,0,255 c0,4,0,0,0,255, i.e. ICM on the byte
    // 2, 3, 4 positions back (the byte right before skipped, mask 0) plus the
    // position mod 2, 3, 4: aligned "sparse" contexts, for 16/32 bit integers,
    // tables, structures, x86 code. Small tables (2^13..2^14 rows, 0.5-1 MB,
    // in cache): about +24% of time. -m5 has them too, each followed by an
    // ISSE (i1, 32-64 MB each): that is where its time goes. Measured on a
    // Debian VM (11.7 GB) and on 116.703 files of msys2: -1.2% and -4.3%
    // over -m4, -m5 being -2.9% and -10.7% at 4.7 and 3.3 times the time
    else if (level==4 || level==6) {
      if (type<12)
        method+=",0";
      else if (type<24)
        method+=","+itos(1+doe8)+",4,0,3"+htsz;
      else if (type<48)
        method+=","+itos(2+doe8)+",5,0,7"+sasz+"1c0,0,511";
      else if (type<900) {
        method+=","+itos(doe8)+"ci1,1,1,1,2a";
        if (level==6) method+="c0,2,0,255c0,3,0,0,255c0,4,0,0,0,255";
        if (type&1) method+="w";
        method+="m";
      }
      else
        method+=","+itos(3+doe8)+"ci1";
    }
    // Slow CM with lots of models
    else {  // 5, 7, 9 (6 is the "m4.5" above, 8 is zstd)
      // Model text files
      method+=","+itos(doe8);
      if (type&1) method+="w2c0,1010,255i1";
      else method+="w1i1";
      method+="c256ci1,1,1,1,1,1,2a";
      // Analyze the data
      const int NR=1<<12;
      int pt[256]={0};  // position of last occurrence
      std::vector<int> r(NR, 0);  // count repetition gaps of length r (65.11i: 16 KB less on the stack)
      const unsigned char* p=in->data();
      if (level>0) {
        for (unsigned i=0; i<n; ++i) {
          if (checkpoint && (i & 65535) == 0) checkpoint(context);
          const int k=i-pt[p[i]];
          if (k>0 && k<NR) ++r[k];
          pt[p[i]]=i;
        }
      }
      // Add periodic models
      int n1=n-r[1]-r[2]-r[3];
      for (int i=0; i<2; ++i) {
        int period=0;
        double score=0;
        int t=0;
        for (int j=5; j<NR && t<n1; ++j) {
          const double s=r[j]/(256.0+n1-t);
          if (s>score) score=s, period=j;
          t+=r[j];
        }
        if (period>4 && score>0.1) {
          method+="c0,0,"+itos(999+period)+",255i1";
          if (period<=255)
            method+="c0,"+itos(period)+"i1";
          n1-=r[period];
          r[period]=0;
        }
        else
          break;
      }
      method+="c0,2,0,255i1c0,3,0,0,255i1c0,4,0,0,0,255i1mm16ts19t0";
    }
  }
  // Compress
  std::string config;
  int args[9]={0};
  config=makeConfig(method.c_str(), args);
  assert(n<=(0x100000u<<args[0])-4096);
  libzpaq::Compressor co;
  co.setOutput(out);
#ifdef DEBUG
  co.setVerify(true);
#endif // corresponds to #ifdef (#ifdef DEBUG)
  StringBuffer pcomp_cmd;
  co.writeTag();
  co.startBlock(config.c_str(), args, &pcomp_cmd);
  std::string cs=itos(n);
  if (comment) cs=cs+" "+comment;
  co.startSegment(filename, cs.c_str());
  auto encode = [&]() {
    if (!checkpoint) { co.compress(); return; }
    do { checkpoint(context); } while (co.compress(16384));
  };
  if (args[1]>=1 && args[1]<=7 && args[1]!=4) {  // LZ77 or BWT
    SortCheckpoint sortCheckpoint(checkpoint, context);
    LZBuffer lz(*in, args);
    co.setInput(&lz);
    encode();
  }
  else {  // compress with e8e9 or no preprocessing
    if (args[1]>=4 && args[1]<=7)
      e8e9(in->data(), in->size());
    co.setInput(in);
    encode();
  }
#ifdef DEBUG  // verify pre-post processing are inverses
  int64_t outsize;
  const char* sha1result=co.endSegmentChecksum(&outsize, dosha1);
  assert(sha1result);
  assert(sha1ptr);
  if (memcmp(sha1result, sha1ptr, 20)!=0)
    error("Pre/post-processor test failed");
#else
  co.endSegment(sha1ptr);
#endif // corresponds to #ifdef (#ifdef DEBUG  // verify pre-post processing are inverses)
  co.endBlock();
}
