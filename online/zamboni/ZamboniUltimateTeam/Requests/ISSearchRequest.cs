using Tdf;
using ZamboniUltimateTeam.Structs;

namespace ZamboniUltimateTeam.Requests;

[TdfStruct]
public struct ISSearchRequest
{
    [TdfMember("CAT")] 
    public CardSubTypeSearchParameter mCategory;

    [TdfMember("CTYP")] 
    public CardSearchTypeParameter mCardType;
    
    [TdfMember("FORM")] 
    public int mFormation;
    
    [TdfMember("IRET")] 
    public byte mIncludeRetired;
    
    [TdfMember("LEAG")] 
    public int mLeagueId;
    
    [TdfMember("LEV")] 
    public int mLevel;

    [TdfMember("MACR")] 
    public int mMaxCredits;
    
    [TdfMember("MAXB")] 
    public int mMaxBuyPrice;
    
    [TdfMember("MICR")] 
    public int mMinCredits;
    
    [TdfMember("MINB")] 
    public int mMinBuyPrice;

    [TdfMember("MYTR")] 
    public int mMyTrades;
    
    // NHL Legacy: nationality (-1 any, 0 Canada; 999 the rest of the world), rating (always 0) and player type (not searched on).
    [TdfMember("NAT")]
    public int mNation;

    [TdfMember("RTNG")]
    public byte mRating;

    [TdfMember("STYL")]
    public sbyte mStyle;

    [TdfMember("NUMR")] 
    public int mNumRetrieve;
    
    [TdfMember("NOAC")] 
    public int mNonActive;
    
    [TdfMember("PLRT")] 
    public SpecialPlayerTypeParameter mSpecialPlayerTypeParameter;
    
    [TdfMember("POS")] 
    public int mPosition;

    [TdfMember("STRT")] 
    public int mStart;
    
    [TdfMember("TEAM")] 
    public int mTeamId;
    
    [TdfMember("UID")] 
    public ulong mUserId;
    
    [TdfMember("ZONE")] 
    public int mFieldZone;
    
}