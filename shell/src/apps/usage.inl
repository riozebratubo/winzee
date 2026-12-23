// What was picked for what was typed, and how much each app is used.
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

// ---- What was picked for what was typed (store::note_pick)
//
// The search ranked by how an app's name holds the query and how much the
// app is used -- never by what the user took the last times they typed that
// query. Now each pick from a search is kept (the query as folded, the app),
// with a score as the launches' (1 a pick, halving every two weeks), and an
// app picked for this query before comes first once its score reaches
// kPickFirst: two picks of the very query, or three of a longer or shorter
// one it begins or is begun by (those count half). One pick alone moves
// nothing: a slip is not learned. (the user's choice.)
struct KeptPick
{
    std::wstring query;   // folded
    std::string  path;
    double       score = 0;   // decayed to when the menu opened
};
std::vector<KeptPick> g_picks;   // read when the menu opens, with the launches
constexpr double      kPickFirst = 1.5;

using store::unix_now;   // the launches' and picks' clock (src/store.h)

// Each app's score for `needle` (folded), by path: only those at kPickFirst or more.
std::unordered_map<std::string, double> picks_for(const std::wstring& needle)
{
    std::unordered_map<std::string, double> sum;
    for (const auto& p : g_picks)
    {
        // (None is kept with no query -- store::note_pick -- but one would
        // begin every query typed.)
        if (p.query.empty())
            continue;
        if (p.query == needle)
            sum[p.path] += p.score;
        else if (p.query.compare(0, needle.size(), needle) == 0 || needle.compare(0, p.query.size(), p.query) == 0)
            sum[p.path] += p.score * 0.5;
    }
    for (auto it = sum.begin(); it != sum.end();)
        it = it->second >= kPickFirst ? std::next(it) : sum.erase(it);
    return sum;
}

void load_launches()
{
    g_launches.clear();
    g_launch_times.clear();
    g_launch_scores.clear();
    g_picks.clear();
    if (store::is_open())
    {
        const int64_t now = unix_now();
        for (const auto& p : store::picks())
            if (const double s = store::launch_score_now(p.score, p.last, now); s > 0.05)
                g_picks.push_back({ store::widen(p.query), p.path, s });
        g_launches       = qry::Launches::LaunchCounts().run(store::db()).values;
        g_launch_times   = qry::Launches::LaunchTimes().run(store::db()).values;
        g_launch_scores  = qry::Launches::LaunchScores().run(store::db()).values;
    }
}

// How much an app is used, 0..1: its launch score decayed to now
// (store::launch_score_now -- each launch adds 1, halving every two weeks),
// taken to 0..1 smoothly: 0 never, a half at four recent launches, nearer 1
// the more. It was the count (each doubling the same, 63 the most) by a step
// for how lately (3, 30, 180 days): an app's rank jumped at those ages, and
// a burst of recent use counted no more than one launch.
constexpr double kHalfUsageScore = 4.0;

double usage_of(const std::string& path, int64_t now)
{
    auto s = g_launch_scores.find(path);
    auto t = g_launch_times.find(path);
    if (s == g_launch_scores.end() || t == g_launch_times.end() || s->second <= 0)
        return 0.0;
    const double score = store::launch_score_now(s->second, t->second, now);
    return score / (score + kHalfUsageScore);
}
