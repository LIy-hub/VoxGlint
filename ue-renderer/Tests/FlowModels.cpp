// Compile with MSVC /std:c++20 /EHsc /O2. Input rows come from compare_flow_models.py.
#include "../Source/MinecraftUEViewer/Private/BridgeFlowModels.h"
#include <chrono>
#include <iostream>
#include <iomanip>
#include <string>
using namespace FlowModels;

int main()
{
    std::cout<<std::setprecision(13);
    std::string Label;
    int N,Model,Limit,Frames;
    double Dt;
    while (std::cin>>Label>>N>>Model>>Limit>>Frames>>Dt)
    {
        Solve S;
        S.C.resize(N);
        for (auto& A:S.C)
        {
            std::cin>>A.X>>A.Z>>A.Page>>A.Bed>>A.H0>>A.Source>>A.Fixed>>A.V[0]>>A.V[1];
            for (int& J:A.To) std::cin>>J;
        }
        if (!std::cin) return 2;
        auto Begin=std::chrono::steady_clock::now();
        S.Init();
        if (Model==0) S.Baseline();
        if (Model==1) S.Project(Limit);
        if (Model==2) for (int F=0;F<Frames && S.Feasible;++F) S.Advance(Dt);
        const double Ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-Begin).count();
        std::cout<<Label<<" "<<S.Feasible<<" "<<S.Iter<<" "<<S.Caps<<" "<<S.Steps<<" "<<S.Lost<<" "
                 <<S.RejectedSink<<" "<<S.MaxDrift<<" "<<S.Error<<" "<<S.MaxResidual<<" "<<Ms<<" "<<S.Converged<<"\n";
        for (int I=0;I<N;++I)
        {
            const auto& A=S.C[I];
            std::cout<<A.H<<" "<<S.Pack(I,0)<<" "<<S.Pack(I,1)<<" "<<(Model==2 ? S.Rates[I].H : 0);
            for (double Q:A.Q) std::cout<<" "<<Q;
            for (double U:A.U) std::cout<<" "<<U;
            std::cout<<"\n";
        }
    }
    return std::cin.eof() ? 0 : 3;
}
