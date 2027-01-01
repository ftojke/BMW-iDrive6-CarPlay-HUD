// QNX ARM only. Exercise the RC4 reader and drawing code against a fake DSI stream.
#define main most_entry
#include "../src/most_daemon.cpp"
#undef main
#include <assert.h>

using namespace hud;
static unsigned polygons[3], texts[3], hidden;
static u8 text[160];  // the last SetText to 82/00: handle, coding, characters, end
static unsigned textLen;
static void construct(void*,void*,void*,int,unsigned,unsigned,unsigned id,const void*,const void*,int) {
    assert(id == kReqProcessMessage);
}
static void capture(void*,const void* data,unsigned len) {
    const u8 *b = static_cast<const u8*>(data);
    assert(len >= 36 && rd32(b+32) == len-36 && b[20] == 0x82);
    unsigned instance = b[21];
    assert(instance == 0 || instance == 2);
    assert(rd16(b+16) == 0x102 && b[24] == 6);
    switch (rd16(b+22)) {
    case 0x21d: ++polygons[instance]; break;
    case 0x210:
        ++texts[instance];
        if (!instance) {
            textLen = len-36;
            assert(textLen <= sizeof text);
            memcpy(text,b+36,textLen);
        }
        break;
    case 0x204: if (len >= 39 && b[38] == 0) ++hidden; break;
    }
}
static int sendOK(void*,int) { return 0; }
static void destroy(void*) {}
static void notify(void*,unsigned) {}
static void inject(u32 id, u8 *data, u32 len) {
    u32 stream[32] = {};
    stream[0x48/4] = id;
    stream[2] = len;
    memcpy(&stream[4], &data, sizeof data);
    onData(0,stream);
}
static bool sent(u8 coding, const char *bytes, unsigned n) {
    return textLen == 3+n && text[2] == coding && !memcmp(text+3,bytes,n);
}
static bool street(const char *s, u8 coding, const char *bytes, unsigned n) {
    setText(hStreet,s);
    return sent(coding,bytes,n);
}
static void answer(u16 h, bool taken, bool named=true) {
    u8 m[36] = {2,0,0,0};
    m[13] = 0x20;  // to device 2000 (us) from 0102
    m[14] = 2; m[15] = 1;
    m[16] = 0x82;
    m[18] = 0x10; m[19] = 2;
    m[20] = taken ? 0xd : 9;
    if (taken || named) {
        m[28] = taken ? 2 : 4;
        m[32] = h >> 8; m[33] = (u8)h;
        m[34] = 6; m[35] = 1;
    } else {
        m[28] = 2;
        m[32] = 6; m[33] = 1;
    }
    inject(kInfoMessage,m,32+m[28]);
}
#define STREET(s,coding,bytes) assert(street(s,coding,bytes,sizeof bytes-1))
static const char lodz16[] = "\x01\x41\0\xf3\0d\x01\x7a\0\0";
static void testTexts() {
    assert(g_encStep == kEncWide16 && g_encFixed < 0);
    g_textOut = g_textIn;
    // what ISO-8859-15 holds is sent exactly as before
    STREET("Terazije",1,"Terazije\0");
    answer(hStreet,true);
    STREET("K\xc3\xb6ln \xe2\x82\xac",1,"K\xf6ln \xa4\0");
    answer(hStreet,true);
    // a refused distance or unit is not held against the street's UTF-16, named or not
    for (int i=0; i<4; ++i) {
        STREET("\xc5\x81\xc3\xb3" "d\xc5\xba",0,lodz16);
        setText(hDist,"200");
        setText(hUnit,"m");
        answer(hStreet,true);
        answer(hDist,false,i&1);
        answer(hUnit,false,i&1);
        assert(g_encStep == kEncWide16 && !g_textRedo);
    }
    // one name the cluster keeps refusing goes in base letters alone, the next one is UTF-16 again
    const char *pil = "Pi\xc5\x82sudskiego \xd0\x96";
    setText(hStreet,pil);
    assert(text[2] == 0);
    answer(hStreet,false,false);
    assert(g_textRedo && g_encStep == kEncWide16);
    setText(hStreet,pil);
    assert(text[2] == 0);
    answer(hStreet,false,false);
    STREET(pil,1,"Pilsudskiego\0");
    answer(hStreet,true);
    STREET("\xc5\x81\xc3\xb3" "d\xc5\xba",0,lodz16);
    answer(hStreet,true);
    // a cluster that never takes UTF-16: UTF-8, then base letters
    g_encTaken = 0;
    g_badText = 0;
    for (int step=kEncWide16; step<kEncLatin; ++step)
        for (int i=0; i<2; ++i) {
            assert(g_encStep == step);
            setText(hStreet,"\xc5\xa0umadijska \xc4\x8d\xc4\x87");
            assert(text[2] == (step == kEncWide16 ? 0 : 2));
            answer(hStreet,false);
        }
    STREET("\xc5\xa0umadijska \xc4\x8d\xc4\x87",1,"\xa6umadijska cc\0");
    answer(hStreet,true);
    g_encStep = kEncWide16;
    g_textRedo = 0;
    // a 6WA stays on UTF-16 for everything, and still romanizes Hangul it refuses
    g_6wb = false;
    STREET("Ab",0,"\0A\0b\0\0");
    answer(hStreet,true);
    setText(hStreet,"\xea\xb0\x95");
    answer(hStreet,false,false);
    assert(g_roman == 1);
    STREET("\xea\xb0\x95",0,"\0G\0a\0n\0g\0\0");
    answer(hStreet,true);
    g_roman = 0;
    g_textRedo = 0;
    g_6wb = true;
}
static void testCoverPriority() {
    g_shown = true;
    g_coverFrom = 0;
    g_coverOff = false;
    g_coverNewPic = false;
    g_coverHadPic = false;
    // Check Control / low-fuel alert lasting > 15 s (e.g. 25 s) still yields instead of locking out.
    g_coverMs = 1000;
    assert(coverStep(1100) && g_coverFrom == 1100 && !g_shown);
    g_coverMs = 24000;
    assert(coverStep(26000) && !g_coverOff);
    // Continuous non-picture chatter past 60 s eventually lets CarPlay draw...
    g_coverMs = 61000;
    assert(!coverStep(62000) && g_coverOff);
    // ...but a sudden graphic safety alert (pictureCall) breaks through immediately!
    g_coverNewPic = true;
    g_coverMs = 62500;
    assert(coverStep(62600) && !g_coverOff && g_coverHadPic);
    // Once the alert goes quiet for >= kCoverMs, cover state resets cleanly for future warnings.
    assert(!coverStep(69000) && !g_coverOff && !g_coverFrom && !g_coverHadPic);
    g_shown = true;
    g_coverMs = 75000;
    assert(coverStep(75200) && !g_coverOff);
    assert(!coverStep(81000));
    g_coverMs = 0;
}
static void testF15Fallback() {
    u16 frame=hFrame, streetHandle=hStreet, dist=hDist, unit=hUnit, a=hBufA, b=hBufB, bar=hBar, visible=g_visible;
    u16 host2=g_hostOf[1];
    bool known=g_mapKnown, fixed=g_textFixed, learnt=g_textsLearnt, wide=g_6wb;
    int layoutGuess=g_layoutGuess;
    bool boxFixed=g_boxFixed, switched=g_f15Switched, measure=g_measureDue, shown=g_shown;
    int car=g_car, mode=g_boxMode;
    Box box=g_box;
    hudh::FieldProbe probe=g_fieldProbe;
    u32 textNo=g_textNo, textOut=g_textOut;
    g_textOut=g_textIn;
    g_shown=false; g_6wb=false; g_layoutGuess=1; g_car=kCarAuto;
    g_mapKnown=false; g_textFixed=false; g_textsLearnt=false; g_hostOf[1]=0;
    hStreet=2; hDist=3; hUnit=4; g_f15Switched=false;
    g_fieldProbe = hudh::FieldProbe();
    answer(2,false,false); answer(3,false,false); answer(4,false,false);
    assert(!fallbackF15());
    answer(2,true); answer(2,false); answer(3,false); answer(4,false);
    assert(!fallbackF15());
    g_fieldProbe = hudh::FieldProbe();
    answer(2,false); answer(3,false); answer(4,false);
    assert(!fallbackF15());
    answer(2,false); answer(3,false); answer(4,false);
    g_layoutGuess=0; assert(!fallbackF15()); g_layoutGuess=1;
    g_mapKnown=true; assert(!fallbackF15()); g_mapKnown=false;
    g_textFixed=true; assert(!fallbackF15()); g_textFixed=false;
    g_textsLearnt=true; assert(!fallbackF15()); g_textsLearnt=false;
    g_6wb=true; assert(!fallbackF15()); g_6wb=false;
    g_hostOf[1]=0x102; assert(!fallbackF15()); g_hostOf[1]=0;
    g_boxFixed=true; g_boxMode=kBoxFit;
    Box fixedBox={10,20,30,40}; g_box=fixedBox;
    assert(fallbackF15());
    assert(hStreet==12 && hDist==16 && hUnit==13 && hBufA==4 && hBufB==5);
    assert(g_boxMode==kBoxFit && g_box.x0==10 && g_box.y0==20 && g_box.x1==30 && g_box.y1==40);
    assert(!fallbackF15());
    g_f15Switched=false; g_mapKnown=false; hStreet=2; hDist=3; hUnit=4; g_boxFixed=false;
    assert(fallbackF15());
    assert(hStreet==12 && hDist==16 && hUnit==13 && hBufA==4 && hBufB==5 && g_measureDue);
    assert(g_boxMode==kBoxFit && g_box.x0==50 && g_box.y0==15 && g_box.x1==130 && g_box.y1==95);
    fitBox(0,0);
    assert(g_boxMode==kBoxFit && g_box.x0==50 && g_box.y0==15 && g_box.x1==130 && g_box.y1==95);
    fitBox(120,72); assert(g_boxMode==kBoxMini);
    hFrame=frame; hStreet=streetHandle; hDist=dist; hUnit=unit; hBufA=a; hBufB=b; hBar=bar; g_visible=visible;
    g_hostOf[1]=host2; g_mapKnown=known; g_textFixed=fixed; g_textsLearnt=learnt; g_6wb=wide; g_layoutGuess=layoutGuess;
    g_boxFixed=boxFixed; g_f15Switched=switched; g_measureDue=measure; g_shown=shown; g_car=car; g_boxMode=mode; g_box=box;
    g_fieldProbe=probe; g_textNo=textNo; g_textOut=textOut;
}
int main() {
    static char client[1024];
    g_cli = client;
    S.setNotif = notify;
    S.streamCtor = construct;
    S.streamWrite = capture;
    S.streamSend = sendOK;
    S.streamDtor = destroy;
    g_attached = 1;
    u8 reg[] = {1,0,0,0,0,0x20};
    u8 hosts[] = {2,0,0,0,2,1,0,0x82,2,1,2,0x82};
    inject(kInfoClientResponse,reg,sizeof reg);
    assert(g_registered && !g_host);
    inject(kAttrRegistry,hosts,sizeof hosts);
    assert(g_host == 0x102 && g_hostOf[1] == 0x102);
    chooseBox();
    use6wb("fixture");
    assert(g_6wb && g_mirror);
    testTexts();
    testF15Fallback();
    texts[0] = texts[2] = 0;
    Guide g;
    assert(!readGuide(g));
    state.active = CP_HG_ACTIVE_GUIDING;
    state.direction = cp::kombi::DIR_LEFT;
    state.unit = cp::kombi::U_M;
    state.distance_m = 300;
    strcpy(state.dist_text,"300");
    strcpy(state.road,"Terazije");
    assert(readGuide(g) && g.type == 1 && !strcmp(g.road,"Terazije"));
    char dn[9], du[8];
    splitDist(g,dn,du);
    assert(!strcmp(dn,"300") && !strcmp(du,"m"));
    drawManeuver(g,dn,du);
    assert(g_shown && polygons[0] && polygons[2] && texts[0]>=3 && texts[2]>=3);
    state.direction = cp::kombi::DIR_ROUNDABOUT_CCW;
    state.roundabout_exit = 3;
    state.lane_count = 2;
    state.lane_kind[0] = 1;
    state.lane_arrow[0] = 6;
    state.lane_arrow[1] = 1;
    assert(readGuide(g) && g.type == 30 && g.nl == 2 && g.lanes[0].hl == -90);
    drawManeuver(g,dn,du);
    state.active = CP_HG_ACTIVE_YIELD;
    assert(!readGuide(g));
    hidden = 0;
    drawClear();
    assert(!g_shown && hidden);
    testCoverPriority();
    onDetached(0);
    assert(!g_registered);
    printf("RC4 MOST PASS polygons %u/%u texts %u/%u\n",polygons[0],polygons[2],texts[0],texts[2]);
    return 0;
}
