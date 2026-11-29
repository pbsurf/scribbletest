// Tests for FilledStrokeBuilder (syncscribble/strokebuilder.cpp) flat pen strokes
// The outline of a flat pen stroke is a ladder of rungs: for each subpath w/ n points, point i pairs w/ point
//  n-1-i.  The stroke is filled w/ nonzero rule, so the fill is the union of the quads between consecutive rungs
//  only if no quad (or lobe of a self-intersecting quad) has the opposite orientation - such a quad leaves a hole
//  or a spike wherever neighboring quads don't cover it twice.  Wide pens w/ closely spaced, jittery input
//  points (e.g. at the slow start and end of a stroke) used to produce many of these.
// Checks: no wrong-orientation area in random wide strokes, also after pen point operations (erase, scaling
//  w/ reflection); removing points (as input filters do) restores the exact state of the builder

#include "scribbletest.h"
#include "strokebuilder.h"
#include "ulib/stringutil.h"

namespace {

uint32_t rngState = 1;
Dim frand()
{
  rngState = rngState*1664525u + 1013904223u;
  return (rngState >> 8)/Dim(1 << 24);
}

Dim signedArea(const std::vector<Point>& poly)
{
  Dim a = 0;
  for(size_t ii = 0, jj = poly.size() - 1; ii < poly.size(); jj = ii++)
    a += cross(poly[jj], poly[ii]);
  return a/2;
}

// intersection of segments p0-p1 and q0-q1, excluding endpoints; NaN if none
Point segIntersect(const Point& p0, const Point& p1, const Point& q0, const Point& q1)
{
  Point dp = p1 - p0, dq = q1 - q0;
  Dim d = cross(dp, dq);
  if(std::abs(d) < 1E-15) return Point(NaN, NaN);
  Dim t = cross(q0 - p0, dq)/d, u = cross(q0 - p0, dp)/d;
  return t > 0 && t < 1 && u > 0 && u < 1 ? p0 + t*dp : Point(NaN, NaN);
}

// total area of quads (or lobes of self-intersecting quads) between rungs w/ orientation opposite to the outline
Dim wrongSignArea(const Path2D& path, Dim* totalArea = NULL)
{
  Dim wrong = 0, total = 0;
  for(int start = 0; start < path.size();) {
    int end = start + 1;
    while(end < path.size() && path.command(end) != Path2D::MoveTo) ++end;
    std::vector<Point> poly;
    for(int ii = start; ii < end; ++ii) poly.push_back(path.point(ii));
    int n = poly.size()/2;
    Dim a = signedArea(poly);
    total += std::abs(a);
    Dim sg = a > 0 ? 1 : -1;
    for(int ii = 0; ii + 1 < n; ++ii) {
      Point l0 = poly[ii], l1 = poly[ii+1], r1 = poly[poly.size() - 2 - ii], r0 = poly[poly.size() - 1 - ii];
      std::vector<std::vector<Point>> lobes;
      Point x = segIntersect(l0, l1, r1, r0);  // rails cross
      Point y = segIntersect(l1, r1, r0, l0);  // rungs cross
      if(!x.isNaN()) lobes = {{l0, x, r0}, {x, l1, r1}};
      else if(!y.isNaN()) lobes = {{l0, l1, y}, {y, r1, r0}};
      else lobes = {{l0, l1, r1, r0}};
      for(auto& lobe : lobes) {
        Dim la = signedArea(lobe)*sg;
        if(la < 0) wrong -= la;
      }
    }
    start = end;
  }
  if(totalArea) *totalArea = total;
  return wrong;
}

// random pen input: wandering direction, speed varying from very slow (dense, jittery points as at the start
//  and end of real strokes) to fast, smoothly varying pressure
std::vector<StrokePoint> randomStroke(Dim width, int npts)
{
  std::vector<StrokePoint> pts;
  Point p(500, 500);
  Dim dir = 2*M_PI*frand(), pr = 0.2 + 0.8*frand();
  for(int ii = 0; ii < npts; ++ii) {
    Dim slow = std::min(ii, npts - 1 - ii) < npts/5 ? 0.05 : 1;  // slow near ends
    Dim step = width*slow*(0.02 + 1.5*frand());
    dir += (frand() - 0.5)*(slow < 1 ? 3.0 : 1.2);  // jitter: large direction changes when slow
    p += step*Point(std::cos(dir), std::sin(dir));
    pr = std::min(Dim(1), std::max(Dim(0.02), pr + (frand() - 0.5)*0.3));
    pts.emplace_back(p.x, p.y, pr);
  }
  return pts;
}

Element* buildStroke(const ScribblePen& pen, const std::vector<StrokePoint>& pts, bool churn = false)
{
  StrokeBuilder* builder = StrokeBuilder::create(pen);
  InputProcessor* proc = builder;  // removePoints is protected in StrokeBuilder subclasses
  for(const StrokePoint& pt : pts) {
    if(churn) {
      // as LowPassIIR does for every point: add provisional point(s) then remove them
      int n = 1 + int(3*frand());
      for(int ii = 0; ii < n; ++ii)
        builder->addInputPoint(StrokePoint(pt.x + 5*frand(), pt.y + 5*frand(), frand()));
      proc->removePoints(n);
    }
    builder->addInputPoint(pt);
  }
  Element* elem = builder->finish();
  delete builder;
  return elem;
}

const Path2D& strokePath(Element* elem) { return *static_cast<SvgPath*>(elem->node)->path(); }

bool samePath(const Path2D& a, const Path2D& b)
{
  if(a.size() != b.size()) return false;
  for(int ii = 0; ii < a.size(); ++ii) {
    if(a.point(ii) != b.point(ii) || a.command(ii) != b.command(ii)) return false;
  }
  return true;
}

}  // namespace

void ScribbleTest::runStrokeTests()
{
  nFailed = 0;
  int nchecks = 0;
  std::string details;
  Timestamp t0 = mSecSinceEpoch();
  auto check = [&](bool ok, const std::string& what) {
    ++nchecks;
    if(!ok) {
      ++nFailed;
      details += "strokes FAIL: " + what + "\n";
    }
    return ok;
  };

  rngState = 1;
  const Dim widths[] = {1, 4, 12, 30};
  Dim maxWrong = 0;
  int nstrokes = 0, ntotalpts = 0;
  for(Dim width : widths) {
    // width = pen.width * pressure (wRatio = 1, prParam = 1)
    ScribblePen flatPen(Color::BLACK, width, ScribblePen::TIP_FLAT | ScribblePen::WIDTH_PR, 1.0, 1.0);
    for(int trial = 0; trial < 50; ++trial) {
      int npts = 3 + int(120*frand());
      std::vector<StrokePoint> pts = randomStroke(width, npts);
      std::string desc = fstring("width %g, stroke %d (%d points)", width, trial, npts);
      Element* elem = buildStroke(flatPen, pts);
      ++nstrokes;
      ntotalpts += strokePath(elem).size()/2;
      Dim area = 0;
      Dim wrong = wrongSignArea(strokePath(elem), &area);
      maxWrong = std::max(maxWrong, wrong/area);
      check(wrong <= 1E-9*area, fstring("%s: wrong orientation area %g (of %g)", desc.c_str(), wrong, area));

      // removing points must restore builder state exactly
      Element* elem2 = buildStroke(flatPen, pts, true);
      check(samePath(strokePath(elem), strokePath(elem2)), desc + ": result differs w/ points added and removed");
      elem2->deleteNode();

      // reflection + scaling via pen points (stroke width unchanged) - pivot rungs must stay on adjacent rungs
      Element* elem3 = buildStroke(flatPen, pts);
      ScribbleTransform tf(Transform2D::scaling(-1.7, 1.3), 1/1.5, 1/1.5);
      elem3->applyTransform(tf);
      elem3->commitTransform();
      wrong = wrongSignArea(strokePath(elem3), &area);
      check(wrong <= 1E-6*area, fstring("%s: wrong orientation area %g (of %g) after reflection", desc.c_str(), wrong, area));
      elem3->deleteNode();

      // erase through the middle of the stroke
      const StrokePoint& mid = pts[pts.size()/2];
      if(elem->freeErase(Point(mid.x - 3*width, mid.y), Point(mid.x + 3*width, mid.y), width/2)) {
        wrong = wrongSignArea(strokePath(elem), &area);
        check(wrong <= 1E-6*area, fstring("%s: wrong orientation area %g (of %g) after erase", desc.c_str(), wrong, area));
      }
      elem->deleteNode();
    }
  }

  // removing all but first point gives single point stroke
  {
    ScribblePen flatPen(Color::BLACK, 10, ScribblePen::TIP_FLAT | ScribblePen::WIDTH_PR, 1.0, 1.0);
    StrokeBuilder* builder = StrokeBuilder::create(flatPen);
    InputProcessor* proc = builder;
    for(const StrokePoint& pt : randomStroke(10, 20))
      builder->addInputPoint(pt);
    proc->removePoints(19);
    check(builder->getPath()->size() == 4, fstring("single point stroke has %d points (expected 4)", builder->getPath()->size()));
    delete builder;
  }

  resultStr = details + fstring("stroke tests: %d checks (%d strokes, %d rungs) completed in %d ms: %d failed; max wrong orientation area fraction %g",
      nchecks, nstrokes, ntotalpts, int(mSecSinceEpoch() - t0), nFailed, maxWrong);
}
