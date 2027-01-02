import FlowEngine
import SwiftUI

/// The pieces that Crop cuts out: what the next model sees.
struct ResultPieces: View {
  let picture: CGImage?
  /// Of the video.
  let size: CGSize
  let pieces: [CGRect]
  /// One for each piece, or none when the piece is an area.
  let rows: [Row]
  let chosen: Row?
  let choose: (Row?) -> Void
  var height: CGFloat = 76

  var body: some View {
    ScrollView {
      LazyVGrid(
        columns: [GridItem(.adaptive(minimum: height * 1.3, maximum: 420), spacing: 8)], spacing: 8
      ) {
        ForEach(Array(pieces.enumerated()), id: \.offset) { i, piece in
          let row = rows.indices.contains(i) ? rows[i] : nil
          let isChosen = row.map { r in chosen?.isSame(r) ?? false } ?? false
          Button {
            choose(row)
          } label: {
            VStack(spacing: 3) {
              PieceView(image: cut(piece))
                .frame(height: rows.isEmpty ? height * 2 : height)
                .overlay {
                  RoundedRectangle(cornerRadius: 6)
                    .strokeBorder(isChosen ? Color(nsColor: BoxLook.chosen) : .clear, lineWidth: 2)
                }
              Text(row?.title ?? "The area").font(.system(size: 11)).foregroundStyle(Look.ink2)
                .lineLimit(1)
            }
          }
          .buttonStyle(.plain)
        }
      }
    }
  }

  private func cut(_ piece: CGRect) -> CGImage? {
    guard let picture, size.width > 0, size.height > 0 else { return nil }
    let (x, y) = (CGFloat(picture.width) / size.width, CGFloat(picture.height) / size.height)
    return picture.cropping(
      to: CGRect(
        x: piece.minX * x, y: piece.minY * y, width: piece.width * x, height: piece.height * y))
  }
}

private struct PieceView: View {
  let image: CGImage?

  var body: some View {
    ZStack {
      RoundedRectangle(cornerRadius: 6).fill(Look.soft)
      if let image {
        Image(decorative: image, scale: 1).resizable().scaledToFit()
      }
    }
    .frame(maxWidth: .infinity)
    .clipShape(.rect(cornerRadius: 6))
  }
}
