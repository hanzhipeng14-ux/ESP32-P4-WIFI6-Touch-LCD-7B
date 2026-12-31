struct RestEditor {
    int screen{},delta{},index{};
    unsigned reason{};
    bool remaining{};
    rest::Status base{};
    const char *notice{};
};
RestEditor correction;
constexpr const char *why_rest[]={"正常行驶","堵车后","休息后","隧道失锁","断电重启","原因不明"};
int rest_key(int x,int y)
{
    x-=686; y-=68;
    if (x<0 || x>=316 || y<0 || y>=448 || y%64>=54 || x%160>=156) return -1;
    return 50+y/64*2+x/160;
}
void rest_press(int key)
{
    auto &c=correction;
    const auto s=rest::status();
    const int k=key-50,row=k/2;
    c.notice=nullptr;
    if (k==12 || (row==6 && c.screen>=4)) { c={}; return; }
    if (!c.screen) {
        if (row>4) return;
        c={}; c.screen=row+1; c.base=s;
        c.remaining=row==1;
        return;
    }
    rest::Action action=rest::Restart;
    if (c.screen<=2) {
        if (row<4) {
            constexpr int steps[]={3600,600,60,1};
            const int delta=c.delta+steps[row]*(k%2?1:-1)*(c.remaining?-1:1);
            const int target=int(c.screen==1?c.base.drive:c.base.rest)+delta;
            if (target<0 || target>(c.screen==1?(c.remaining?14400:604800):1200))
                c.notice="超出可调范围";
            else c.delta=delta;
            return;
        }
        if (row==4) { c.reason=(c.reason+1)%6; return; }
        if (row==5 && c.screen==1) { c.remaining=!c.remaining; return; }
        if (k!=13) return;
        action=c.screen==1?rest::Driving:rest::Resting;
    } else if (c.screen==3) {
        if (k!=13) return;
        c.reason=5;
    } else if (c.screen==4) {
        if (row==0) c.index=1-c.index;
        return;
    } else if (c.screen==5) {
        if (row==2) { c.screen=6; return; }
        if (row>1) return;
        action=row?rest::ToggleMargin:rest::ToggleLearning;
    } else {
        if (k!=11) return;
        action=rest::ResetLearning;
    }
    if (rest::command(action,c.delta,c.reason,c.base.serial)) c={};
    else c.notice="请稳定停车，状态变化后重新进入";
}
void paint_rest(Painter &p)
{
    const auto &c=correction;
    const auto s=rest::status();
    static char lines[7][72];
    p.section(266,22,"出行设置  /  疲劳提醒");
    p.text(690,25,s.locked?(s.stopped?"已稳定停车":"行驶中或等待停车确认"):"等待有效定位",s.stopped?aqua:muted);
    auto button=[&](int k,const char *name,bool half=false) {
        const int x=686+160*(k%2),y=68+64*(k/2);
        const bool down=pad.down==50+k || (!half && pad.down==51+k);
        const bool danger=(c.screen==3 || c.screen==6) && k%2;
        p.rect(x,y,half?156:316,54,12,down?0x086780:danger?0x692438:0x172f4b,danger?0xff7379:0x326083);
        p.text(x+14,y+14,name,down?aqua:white);
    };
    auto clockline=[&](int i,int y,const char *name,unsigned t) {
        snprintf(lines[i],72,"%s   %02u:%02u:%02u",name,t/3600,t/60%60,t%60);
        p.text(272,y,lines[i],aqua);
    };
    p.rect(254,68,416,373,16,0x102943,0x225174,0x091a30);
    if (c.screen==4) {
        button(0,c.index?"最近五条":"更早五条");
        for (int i=0;i<5;i++) {
            const auto e=rest::history(c.index*5+i);
            if (!e.utc && !e.drive && !e.rest && !e.delta && !e.metres) continue;
            snprintf(lines[i],72,"%s  %s  %+d 秒",e.kind==rest::Restart?"北斗确认":
                e.kind==rest::Driving?"驾驶":"休息",e.kind==rest::Restart?"重新计时":why_rest[e.reason%6],int(e.delta));
            p.text(272,92+62*i,lines[i]);
        }
        p.text(272,404,"按最近操作排序，最多十条",muted);
    } else if (c.screen==5) {
        for (unsigned i=0;i<6;i++) {
            const auto v=rest::insight(i);
            snprintf(lines[i],72,"%s  %u 次  平均 %+d 秒",why_rest[i],v.count,v.mean);
            p.text(272,88+48*i,lines[i]);
        }
        snprintf(lines[6],72,"当前提前 %u 秒，仅提前提醒",unsigned(s.margin));
        p.text(272,392,lines[6],aqua);
        button(0,s.learning?"偏差学习  开":"偏差学习  关");
        button(2,s.automatic?"自动提前提醒  开":"自动提前提醒  关");
        button(4,"清除学习数据");
    } else if (c.screen==6) {
        p.text(272,120,"确认清除偏差样本和提前量？");
        p.text(272,180,"保留计时和校准历史",muted);
        button(11,"确认清除",true);
    } else {
        clockline(0,90,"驾驶累计",s.drive);
        clockline(1,140,"停车计时",s.rest);
        if (!c.screen) {
            button(0,"校准驾驶时间"); button(2,"校准休息时间");
            button(4,"北斗确认后重新计时"); button(6,"校准历史"); button(8,"偏差学习");
            p.text(272,200,s.uncertain?"计时待核对":s.alarm?"已满四小时，请安全停车":"请以北斗计时为准",0xffc362);
            p.text(272,260,s.clock?"系统时间可用":"时间待同步",muted);
            p.text(272,312,s.archive?"校准记录待写入 TF":"稳定停车后可校准",muted);
            p.text(272,376,"连续停车满20分钟，建议再休息3分钟");
        } else if (c.screen==3) {
            p.text(272,215,"北斗已确认可以重新计时？",0xffbd63);
            p.text(272,274,"确认后清零本轮，下次起步开始");
            p.text(272,330,"保留历史和轨迹",muted);
            button(13,"确认重计",true);
        } else {
            constexpr const char *keys[]={"- 1 小时","+ 1 小时","- 10 分","+ 10 分","- 1 分","+ 1 分","- 1 秒","+ 1 秒"};
            for (int i=0;i<8;i++) button(i,keys[i],true);
            const int target=int(c.screen==1?c.base.drive:c.base.rest)+c.delta;
            const int value=c.remaining?(c.screen==1?14400:1200)-target:target;
            if (value>=0) clockline(2,210,c.remaining?"北斗剩余":"北斗累计",unsigned(value));
            else p.text(272,210,"已超时，请切换累计");
            p.text(272,268,"按进入页面时的读数校准");
            p.text(272,320,"编辑期间计时继续，保存时应用差值",muted);
            snprintf(lines[3],72,"原因  %s  /  点击切换",why_rest[c.reason]);
            button(8,lines[3]);
            if (c.screen==1) button(10,c.remaining?"切换到累计时间":"切换到剩余时间");
            button(13,"保存校准",true);
        }
    }
    if (c.screen) button(12,"返回",c.screen<4);
    p.text(266,464,c.notice?c.notice:s.error?"保存失败，等待重试":s.pending?"正在保存":
        s.result==-2?"待归档已满，请检查 TF 卡":s.result<0?"未应用，请核对停车状态和调整范围":
        s.result==2?"已保存":"请停车后操作",0xffca78);
}
