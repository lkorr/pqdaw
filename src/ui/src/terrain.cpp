// VS.0: the face's handle on a GPU terrain (pq/ui/terrain.h).

#include "pq/ui/terrain.h"

#include <algorithm>

#include "pq/ui/renderer.h"
#include "pq/ui/texture_pool.h"

namespace pq::ui {

namespace {
// The texture for a picture of `need` px: a step up in size with room to grow (a zoom or a resize makes a new texture a
// few times, not every frame), kept until it is more than twice too large.
uint32_t sizeFor(uint32_t need, uint32_t have) noexcept {
  if (need <= have && have <= 2 * need + 128) return have;
  const uint32_t room = have == 0 ? need : need + need / 4;  // (the first one: as it is asked for)
  return (room + 63) / 64 * 64;
}
}  // namespace

Terrain::~Terrain() { release(); }

bool Terrain::attached() const noexcept { return pool_ != nullptr && pool_->attached() && levels_ != 0; }

void Terrain::release() {
  if (pool_)
    for (const TextureId id : {levels_, palette_, out_, sheet_})
      if (id != 0) pool_->destroy(id);
  pool_.reset();
  levels_ = palette_ = out_ = sheet_ = 0;
  second_ = 0;
  sheetCols_ = 0, sheetLook_ = {}, ribs_.clear();
  outW_ = outH_ = w_ = h_ = 0;
  rows_.clear();
  picture_ = {};  // (its texture is another pool's)
  dirty_ = true;
}

bool Terrain::attach(TexturePool* pool, uint32_t more, bool second) {
  if (pool == pool_.get() && attached() && slots_ == kTerrainSlots + 1 + more && second == (second_ != 0)) return false;
  release();
  if (pool == nullptr || !pool->attached()) return false;
  pool_ = pool->share();
  slots_ = kTerrainSlots + 1 + more;
  second_ = second ? slots_ : 0;
  auto levels = pool_->createLevels(kTerrainCols, slots_ + (second ? kTerrainSlots : 0), -200.0f);
  if (levels) levels_ = *levels;
  auto palette = pool_->create(kTerrainPalette, kTerrainPalette, TextureFilter::Linear);
  if (palette) palette_ = *palette;
  if (levels_ == 0 || palette_ == 0) {
    release();
    return false;
  }
  return true;
}

void Terrain::setLevels(uint32_t slot, std::span<const float> levels) {
  const auto n = static_cast<uint32_t>(levels.size() / kTerrainCols);
  if (!attached() || n == 0 || slot + n > slots_) return;
  (void)pool_->update(levels_, {0, slot, kTerrainCols, n}, {reinterpret_cast<const uint8_t*>(levels.data()), levels.size_bytes()});
  slices_ += n;
  dirty_ = true;
}

void Terrain::setSecond(uint32_t slot, std::span<const float> levels, uint32_t cols) {
  if (!attached() || second_ == 0 || cols == 0 || cols > kTerrainCols) return;
  const auto n = static_cast<uint32_t>(levels.size() / cols);
  if (n == 0 || slot + n > kTerrainSlots) return;
  (void)pool_->update(levels_, {0, second_ + slot, cols, n}, {reinterpret_cast<const uint8_t*>(levels.data()), levels.size_bytes()});
  dirty_ = true;
}

bool Terrain::attachSheet(uint32_t cols) {
  if (!attached() || cols == sheetCols_) return false;
  if (sheet_ != 0) pool_->destroy(sheet_);
  sheet_ = 0, sheetCols_ = 0, dirty_ = true;
  if (cols == 0) return false;
  auto heights = pool_->createLevels(cols, kTerrainSlots + 1, 0.0f);
  if (!heights) return false;
  sheet_ = *heights, sheetCols_ = cols;
  return true;
}

void Terrain::setSheet(uint32_t slot, std::span<const float> db) {
  if (!attached() || sheet_ == 0) return;
  const auto n = static_cast<uint32_t>(db.size() / sheetCols_);
  if (n == 0 || slot + n > kTerrainSlots + 1) return;
  (void)pool_->update(sheet_, {0, slot, sheetCols_, n}, {reinterpret_cast<const uint8_t*>(db.data()), db.size_bytes()});
  sheets_ += n;
  dirty_ = true;
}

void Terrain::setPalette(std::span<const Rgba> colours) {
  if (!attached() || colours.size() != static_cast<size_t>(kTerrainPalette) * kTerrainPalette) return;
  (void)pool_->update(palette_, {0, 0, kTerrainPalette, kTerrainPalette}, {reinterpret_cast<const uint8_t*>(colours.data()), colours.size_bytes()});
  dirty_ = true;
}

bool Terrain::render(uint32_t w, uint32_t h, std::span<const TerrainRow> rows, const TerrainView& view, const TerrainLine& line) {
  TerrainPass s;
  s.rows = rows, s.view = view, s.line = line;
  return renderPass(w, h, s);
}

bool Terrain::render(uint32_t w, uint32_t h, std::span<const TerrainRow> rows, const TerrainView& view, const TerrainPicture& picture,
                     std::span<const TerrainRowLook> looks, std::span<const TerrainCurve> curves, const TerrainSheet& sheet, std::span<const TerrainRow> ribs) {
  if (picture.texture == 0 || rows.empty() || looks.size() != rows.size() || curves.size() > kTerrainMaxCurves) return false;
  TerrainPass s;
  s.rows = rows, s.view = view, s.picture = picture, s.looks = looks, s.curves = curves, s.sheet = sheet, s.ribs = ribs;
  s.picture.front = std::min(picture.front, static_cast<uint32_t>(rows.size() - 1));
  return renderPass(w, h, s);
}

bool Terrain::renderPass(uint32_t w, uint32_t h, const TerrainPass& s) {
  if (!attached() || w == 0 || h == 0 || s.rows.empty() || s.rows.size() > kTerrainMaxRows + kTerrainMoreRows) return false;
  const auto same = [](const auto& a, const auto& b) { return std::equal(a.begin(), a.end(), b.begin(), b.end()); };
  if (!dirty_ && out_ != 0 && w == w_ && h == h_ && s.view == view_ && s.line == line_ && s.picture == picture_ && same(s.rows, rows_) &&
      same(s.looks, looks_) && same(s.curves, curves_) && s.sheet == sheetLook_ && same(s.ribs, ribs_))
    return true;
  const uint32_t tw = sizeFor(w, outW_), th = sizeFor(h, outH_);
  if (out_ == 0 || tw != outW_ || th != outH_) {
    if (out_ != 0) pool_->destroy(out_);
    out_ = 0;
    auto t = pool_->createTarget(tw, th);
    if (!t) return false;
    out_ = *t;
    outW_ = tw;
    outH_ = th;
  }
  TerrainPass pass = s;
  pass.out = out_, pass.levels = levels_, pass.palette = palette_, pass.second = second_, pass.w = w, pass.h = h;
  if (!pool_->renderTerrain(pass)) {
    dirty_ = true;
    w_ = h_ = 0;  // (nothing to draw)
    return false;
  }
  w_ = w;
  h_ = h;
  rows_.assign(s.rows.begin(), s.rows.end());
  view_ = s.view;
  line_ = s.line;
  picture_ = s.picture;
  looks_.assign(s.looks.begin(), s.looks.end());
  curves_.assign(s.curves.begin(), s.curves.end());
  sheetLook_ = s.sheet;
  ribs_.assign(s.ribs.begin(), s.ribs.end());
  dirty_ = false;
  ++renders_;
  return true;
}

void Terrain::draw(DrawList& dl, float x, float y, uint32_t alpha) const {
  if (!attached() || out_ == 0 || w_ == 0 || alpha == 0) return;
  const auto a = static_cast<uint8_t>(std::min(alpha, 255u));
  const BlendMode was = dl.blend();
  dl.setBlend(BlendMode::Premultiplied);
  dl.addImage(out_, {x, y, x + static_cast<float>(w_), y + static_cast<float>(h_)}, {0.0f, 0.0f},
              {static_cast<float>(w_) / static_cast<float>(outW_), static_cast<float>(h_) / static_cast<float>(outH_)}, rgba(a, a, a, a));
  dl.setBlend(was);
}

}  // namespace pq::ui
