#include <mv/app.hpp>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
int checks{};
void check(bool value,const char* name) {++checks;if(!value)throw std::runtime_error(name);}
void command_gating() {
    mv::CommandState s;s.selection=true;s.current=true;s.decoded=true;
    check(s.can_mark(mv::PhotoSelectionStatus::Picked),"decoded pending can be picked");
    check(s.can_mark(mv::PhotoSelectionStatus::Skipped),"pending can be skipped");
    check(!s.can_mark(mv::PhotoSelectionStatus::Pending),"pending reset is a no-op");
    s.decoded=false;
    check(!s.can_mark(mv::PhotoSelectionStatus::Picked),"missing decoder forbids pick");
    check(s.can_mark(mv::PhotoSelectionStatus::Skipped),"missing decoder still permits skip");
    s.status=mv::PhotoSelectionStatus::Skipped;
    check(s.can_mark(mv::PhotoSelectionStatus::Pending),"failed image can reset to pending");
    s.decoded=true;
    bool mv::CommandState::* flags[]={&mv::CommandState::duplicates,&mv::CommandState::grid,&mv::CommandState::loading,&mv::CommandState::scanning,&mv::CommandState::opening,&mv::CommandState::trashing,&mv::CommandState::transitioning,&mv::CommandState::modal,&mv::CommandState::text_editing,&mv::CommandState::ime_composing};
    for(auto flag:flags){s.*flag=true;check(!s.can_mark(mv::PhotoSelectionStatus::Picked),"busy, modal, text, or IME suppresses photo marking");s.*flag=false;}
    s.current=false;check(!s.can_mark(mv::PhotoSelectionStatus::Picked),"empty session cannot mark");
    s.current=true;s.selection=false;check(!s.can_mark(mv::PhotoSelectionStatus::Picked),"browse mode cannot mark");
}
void layout_contracts() {
    auto wide=mv::workspace_layout({1100,760},true,false,false,true);
    check(wide.header.height==72&&wide.footer.height==72&&wide.thumbnails.height==112,"wide selection rows");
    check(wide.canvas.y==72&&wide.canvas.height==504,"wide canvas leaves exact header footer strip");
    check(wide.footer.y+wide.footer.height==wide.thumbnails.y,"selection actions precede thumbnail strip");
    check(wide.thumbnails.y+wide.thumbnails.height==760,"thumbnail strip is the last row");
    auto small=mv::workspace_layout({420,290},true,false,false,true);
    check(small.header.height==100&&small.thumbnails.height==0,"short window hides strip");
    check(small.canvas.height==118,"minimum selection retains canvas");
    auto grid=mv::workspace_layout({1100,760},true,true,false,true);
    check(grid.thumbnails.height==0&&grid.canvas.height==616,"grid uses thumbnail space");
    check(mv::workspace_layout({859,900},false,false,true,false).compact_duplicates,"duplicates compact by width");
    check(mv::workspace_layout({1200,499},false,false,true,false).compact_duplicates,"duplicates compact by height");
    check(!mv::workspace_layout({860,500},false,false,true,false).compact_duplicates,"duplicates wide exact threshold");
}
void virtual_grid_contracts() {
    const auto g=mv::grid_layout(1100,600,0,5000);
    check(g.columns==5,"grid keeps 188 DIP column target");
    check(g.last-g.first<=100,"5000 photos have bounded realized cards");
    const auto scrolled=mv::grid_layout(1100,600,3000,5000);
    check(scrolled.first>0&&scrolled.last-scrolled.first<=100,"scrolled realization remains bounded");
    check(mv::grid_layout(420,160,0,0).last==0,"empty grid has zero realized cards");
    const auto one=mv::grid_layout(80,160,0,1);
    check(one.columns==1&&one.cell_width>0&&one.last==1,"very narrow grid remains valid");
    check(g.extent==scrolled.extent,"scroll offset does not change scroll extent");
}
void held_key_contracts() {
    check(!mv::repeatable_command(mv::Command::Pick),"holding P cannot mark unseen photos");
    check(!mv::repeatable_command(mv::Command::Skip),"holding X cannot skip unseen photos");
    check(!mv::repeatable_command(mv::Command::Trash),"holding Delete cannot open repeated confirmations");
    check(mv::repeatable_command(mv::Command::Next),"held arrow preserves navigation repeat");
    check(mv::repeatable_command(mv::Command::ZoomIn),"held zoom preserves zoom repeat");
}
}
int main() {
    try{command_gating();layout_contracts();virtual_grid_contracts();held_key_contracts();std::cout<<checks<<" native UI contract checks passed\n";return 0;}
    catch(const std::exception& e){std::cerr<<"UI contract failure: "<<e.what()<<'\n';return 1;}
}
