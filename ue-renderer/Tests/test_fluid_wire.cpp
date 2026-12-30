#include "BridgeFluidTable.h"
#include <fstream>
#include <iterator>
#include <cassert>
#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    assert(argc == 2);
    std::ifstream file(argv[1], std::ios::binary);
    std::vector<unsigned char> bytes(std::istreambuf_iterator<char>{file}, {});
    constexpr int offset = 5+36+5*101+8+32;
    assert(bytes.size() > offset);
    auto* tail = bytes.data()+offset;
    auto* counts = bytes.data()+17;
    unsigned int size = static_cast<unsigned int>(bytes.size()-offset);
    auto valid = [&](unsigned int length, bool build) {
        BridgeFluid::FTable table;
        return table.Parse(tail, length, counts, build);
    };
    assert(BridgeFluid::Read32(bytes.data()) == bytes.size()-4);
    assert(BridgeFluid::Read32(tail-36) == BridgeFluid::Marker);
    BridgeFluid::FTable original;
    assert(valid(size,false) && original.Parse(tail,size,counts,true));
    assert(original.VoxelBytes==4 && BridgeFluid::Read32(tail)==0x10203040 && original.Left==2);
    unsigned char native=0;
    assert(!original.Find(0,0,native));
    const auto* w=original.Find(4,0,native);
    assert(w && native==5 && w->Family==2 && w->Motion==123 && w->R==128);
    assert(original.Find(4,1,native)==w);
    auto* melt=original.Find(5,0,native);
    assert(melt && melt->Family==3 && melt->Motion==51);
    assert(!original.Find(5,1,native) && !original.Find(5,2,native));
    for (unsigned int i=0;i<size;++i) assert(!valid(i,true));
    auto reject=[&](unsigned int i, unsigned char value){
        auto old=tail[i];
        tail[i]=value;
        assert(!valid(size,false) && !valid(size,true));
        tail[i]=old;
    };
    reject(4,255); reject(5,0); reject(size-16,1); reject(size-1,0);
    reject(size-40,6); reject(size-39,4); reject(size-37,2);
    reject(size-33,2); reject(size-29,0); reject(size-28,4);
    reject(size-8,255); reject(size-12,255);
    std::ifstream customFile(std::string(argv[1]) + ".rich", std::ios::binary);
    std::vector<unsigned char> rich(std::istreambuf_iterator<char>{customFile}, {});
    assert(rich.size() > offset);
    tail = rich.data()+offset;
    counts = rich.data()+17;
    size = static_cast<unsigned int>(rich.size()-offset);
    BridgeFluid::FTable custom, previous;
    assert(!previous.Parse(tail, size, counts, false, false));
    for (unsigned char flags = 0; flags <= 4; flags += 2) {
        BridgeFluid::FTable incomplete;
        assert(!incomplete.Parse(tail, size, counts, false, true, flags));
    }
    assert(valid(size,false) && custom.Parse(tail,size,counts,true));
    assert(custom.VoxelBytes==0);
    auto* steel=custom.Find(0,0,native);
    assert(steel && steel->Custom && steel->Family==3 && steel->Settings==0x9c07 && native==0);
    auto* honey=custom.Find(4,1,native);
    assert(honey && honey->Custom && honey->Family==2 && honey->Settings==0x5327 && honey->R==0xd4 && native==5);
    for (unsigned int i=0;i<size;++i) assert(!valid(i,false) && !valid(i,true));
    reject(10,0x81); reject(15,0x80); reject(size-15,1);
    std::cout << "PASS optics schema 2, old receiver and missing scene flags rejected, no voxel, profile flags, truncations\n";
    std::ifstream denseFile(std::string(argv[1]) + ".dense", std::ios::binary);
    std::vector<unsigned char> dense(std::istreambuf_iterator<char>{denseFile}, {});
    assert(dense.size()>10553);
    tail=dense.data()+5+36+101*104+8;
    counts=dense.data()+17;
    size=static_cast<unsigned int>(dense.data()+dense.size()-tail);
    BridgeFluid::FTable map;
    assert(valid(size,false) && map.Parse(tail,size,counts,true) && map.Dense);
    assert(!map.Find(0,2,native) && !map.Find(5,100,native));
    for (unsigned int i=0;i<100;++i) {
        auto* p=map.Find(5,i,native);
        assert(p && p->Family==2+i%2 && native==5);
    }
    for (unsigned int i=0;i<size;++i) assert(!valid(i,true));
    reject(size-16-208+6,255);
    reject(size-16-208+7,4);
    reject(size-9,103);
    std::cout << "PASS dense lookups, absent faces, lengths, native and directory bounds\n";
    std::cout << "PASS Java -> C++ mixed sorted runs, voxel, legacy, limit, "
              << (bytes.size()-offset) << " truncations and 12 malformed records\n";
}
