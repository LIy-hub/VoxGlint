#pragma once

// The water adapter supplies the mask, measured surface, permitted links,
// and velocity calibration. This solver has no knowledge of wire records,
// fluid IDs or material bindings. Units are blocks (metres) and seconds.
#include <algorithm>
#include <cmath>
#include <vector>

namespace FlowModels
{
    struct Cell
    {
        int X=0, Z=0, Page=0, To[4]={-1,-1,-1,-1};
        double Bed=0, H0=0, Source=0, V[2]={};
        enum class DepthSource { Unknown, SurfaceAndBed, Truncated, MeasuredFixture };
        DepthSource Evidence=DepthSource::SurfaceAndBed;
        bool Fixed=false, Moving=true;
        double H=0, M[2]={}, U[4]={}, Q[4]={};
    };

    struct Solve
    {
        std::vector<Cell> C;
        int Iter=0, Caps=0, Steps=0;
        double Lost=0, RejectedSink=0, MaxDrift=0, Error=0, MaxResidual=0;
        bool Feasible=true, Converged=true;
        double SlopeWeight=.65;
        bool KnownDepth() const
        {
            for (const auto& A:C) if ((A.Evidence!=Cell::DepthSource::SurfaceAndBed && A.Evidence!=Cell::DepthSource::MeasuredFixture) || !(A.H0>0)) return false;
            return true;
        }
        static double Depth(const Cell& A,const Cell& B) { return (A.H+B.H)*0.5; }
        static double Clamp(double U) { return std::clamp(U,-1.,1.); }
        void Init()
        {
            Feasible=Converged=true;
            Iter=Caps=Steps=0;
            Lost=RejectedSink=MaxDrift=Error=MaxResidual=0;
            for (auto& A:C)
            {
                A.H=A.H0;
                A.M[0]=A.M[1]=0;
                for (int D=0;D<4;++D)
                {
                    A.U[D]=A.Q[D]=0;
                    if (A.To[D]<0) continue;
                    const Cell& B=C[A.To[D]];
                    if (!A.Moving && !B.Moving) continue;
                    const int K=D>>1;
                    A.U[D]=Clamp((D%2 ? .5 : -.5)*(A.V[K]+B.V[K])+SlopeWeight*(A.Bed+A.H0-B.Bed-B.H0));
                }
            }
        }
        void Baseline()
        {
            for (Iter=0;Iter<4;++Iter)
            {
                for (auto& A:C)
                {
                    double In=0,Out=0;
                    for (double U:A.U) { In+=std::max(-U,0.); Out+=std::max(U,0.); }
                    if (In<=0 || Out<=0 || A.Fixed) continue;
                    const double Scale=std::clamp(.5+.5*In/Out,.6,1.5);
                    // Apply outgoing scales first; adjacent incoming edges
                    // are replaced only after every scale has been evaluated.
                    for (int D=0;D<4;++D) if (A.U[D]>0)
                    {
                        Caps+=A.U[D]*Scale>1.;
                        A.U[D]=Clamp(A.U[D]*Scale);
                    }
                }
                for (auto& A:C) for (int D=0;D<4;++D)
                    if (A.U[D]>0) C[A.To[D]].U[D^1]=-A.U[D];
            }
            ToFlux();
        }
        void ToFlux()
        {
            for (auto& A:C) for (int D=0;D<4;++D)
                if (A.To[D]>=0) A.Q[D]=A.U[D]*Depth(A,C[A.To[D]]);
        }
        // Equal-weight least squares. Solve Lp = S - div(q0) on each
        // compatible component with unpreconditioned conjugate gradients.
        void Project(int Limit)
        {
            if (!KnownDepth()) { Feasible=false; return; }
            ToFlux();
            const int N=int(C.size());
            std::vector<int> Seen(N),Queue;
            for (int I=0;I<N;++I) if (!Seen[I])
            {
                Queue.clear(); Queue.push_back(I); Seen[I]=1;
                double Net=0;
                for (size_t T=0;T<Queue.size();++T)
                {
                    const auto& A=C[Queue[T]];
                    Net+=A.Source;
                    for (int J:A.To) if (J>=0 && !Seen[J]) { Seen[J]=1; Queue.push_back(J); }
                }
                if (std::abs(Net)>1.e-9) { Feasible=false; return; }
            }
            std::vector<double> P(N),R(N),Dir(N),LD(N);
            double Norm=0;
            for (int I=0;I<N;++I)
            {
                R[I]=C[I].Source;
                for (double Q:C[I].Q) R[I]-=Q;
                Dir[I]=R[I]; Norm+=R[I]*R[I];
            }
            for (Iter=0;Iter<Limit && Norm>1.e-18;++Iter)
            {
                double Den=0;
                for (int I=0;I<N;++I)
                {
                    LD[I]=0;
                    for (int J:C[I].To) if (J>=0) LD[I]+=Dir[I]-Dir[J];
                    Den+=Dir[I]*LD[I];
                }
                if (Den<=0) { Feasible=false; return; }
                double Next=0;
                for (int I=0;I<N;++I)
                {
                    P[I]+=Norm/Den*Dir[I]; R[I]-=Norm/Den*LD[I]; Next+=R[I]*R[I];
                }
                for (int I=0;I<N;++I) Dir[I]=R[I]+Next/Norm*Dir[I];
                Norm=Next;
            }
            Converged=Norm<=1.e-18;
            for (int I=0;I<N;++I) for (int D=0;D<4;++D)
            {
                auto& A=C[I];
                int J=A.To[D];
                if (J<0) continue;
                A.Q[D]+=P[I]-P[J];
                A.U[D]=A.Q[D]/Depth(A,C[J]);
                Caps+=std::abs(A.U[D])>1.;
            }
        }

        struct Rate { double H=0,M[2]={}; };
        std::vector<Rate> Rates;
        // Hydrostatic reconstruction + local Lax-Friedrichs. Mirror the
        // momentum normal to impermeable edges. No bed-normal mass flux.
        void Advance(double Seconds)
        {
            if (!KnownDepth()) { Feasible=false; return; }
            constexpr double Gravity=9.81;
            for (int Sub=0;Seconds>1.e-10 && Sub<32;++Sub)
            {
                double Speed=.01;
                for (const auto& A:C)
                    Speed=std::max(Speed,(std::abs(A.M[0])+std::abs(A.M[1]))/std::max(A.H,1.e-9)+2*std::sqrt(Gravity*A.H));
                const double Dt=std::min(Seconds,.42/Speed);
                Seconds-=Dt;
                ++Steps;
                Rates.assign(C.size(),Rate{});
                for (size_t I=0;I<C.size();++I)
                {
                    auto& A=C[I];
                    auto& R=Rates[I];
                    const double S=std::max(A.Source,-.1*A.H/Dt);
                    RejectedSink+=(S-A.Source)*Dt;
                    R.H=S;
                    for (int K=0;K<2;++K)
                        R.M[K]=S*(S>0 ? A.V[K] : A.M[K]/std::max(A.H,1.e-9));
                    for (int D=0;D<4;++D)
                    {
                        const int Axis=D/2;
                        const double Sign=D%2 ? 1. : -1.;
                        const bool Wall=A.To[D]<0;
                        const auto& B=Wall ? A : C[A.To[D]];
                        double L[2],U[2];
                        for (int K=0;K<2;++K)
                        {
                            L[K]=A.M[K]/std::max(A.H,1.e-9);
                            U[K]=B.M[K]/std::max(B.H,1.e-9);
                        }
                        if (Wall) U[Axis]=-L[Axis];
                        const double Bed=std::max(A.Bed,B.Bed);
                        const double H=std::max(0.,A.H+A.Bed-Bed), J=std::max(0.,B.H+B.Bed-Bed);
                        const double VL=Sign*L[Axis], VR=Sign*U[Axis];
                        const double Wave=std::max(std::abs(VL)+std::sqrt(Gravity*H),std::abs(VR)+std::sqrt(Gravity*J));
                        A.Q[D]=.5*(H*VL+J*VR-Wave*(J-H));
                        R.H-=A.Q[D];
                        A.U[D]=A.Q[D]/std::max(1.e-9,.5*(H+J));
                        Caps+=std::abs(A.U[D])>1.;
                        for (int K=0;K<2;++K)
                            R.M[K]-=.5*(H*VL*L[K]+J*VR*U[K]-Wave*(J*U[K]-H*L[K]));
                        R.M[Axis]-=Sign*Gravity*(.25*(H*H+J*J)+.5*(A.H*A.H-H*H));
                    }
                }
                double Sum=0;
                for (size_t I=0;I<C.size();++I)
                {
                    auto& A=C[I];
                    const double Old=A.H;
                    A.H+=Dt*Rates[I].H;
                    if (!(A.H>=0) || !std::isfinite(A.H)) { Feasible=false; return; }
                    for (int K=0;K<2;++K) A.M[K]+=Dt*Rates[I].M[K];
                    double Residual=(A.H-Old)/Dt-A.Source;
                    for (double Q:A.Q) Residual+=Q;
                    MaxResidual=std::max(MaxResidual,std::abs(Residual));
                    Sum+=Residual;
                    MaxDrift=std::max(MaxDrift,std::abs(A.H-A.H0));
                }
                Error+=Sum*Dt;
            }
            Lost+=Seconds;
        }
        unsigned Pack(int I,int Axis) const
        {
            const auto& A=C[I];
            unsigned Bits=0;
            for (int D=0;D<4;++D)
            {
                double V=(D%2 ? 1. : -1.)*A.U[D];
                if (D/2!=Axis)
                {
                    V=0;
                    if (A.To[D]>=0)
                    {
                        const auto& B=C[A.To[D]];
                        int K=Axis*2;
                        V=.25*(A.U[K+1]-A.U[K]+B.U[K+1]-B.U[K]);
                    }
                }
                Bits|=unsigned(31+int(std::floor(31*Clamp(V)+.5)))<<(6*D);
            }
            return Bits;
        }
    };
}
