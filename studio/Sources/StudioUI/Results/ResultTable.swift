import FlowEngine
import FlowModel
import SwiftUI

/// One line for each thing. What the node has made is marked "new".
struct ResultTable: View {
  let table: RowTable
  let rows: [Row]
  let chosen: Row?
  let choose: (Row?) -> Void

  private static let height: CGFloat = 24

  var body: some View {
    ScrollView([.horizontal, .vertical]) {
      LazyVStack(alignment: .leading, spacing: 0, pinnedViews: .sectionHeaders) {
        Section {
          ForEach(Array(rows.enumerated()), id: \.offset) { i, row in
            line(row, isEven: i.isMultiple(of: 2))
          }
        } header: {
          header
        }
      }
      .frame(minWidth: width, alignment: .leading)
    }
    .defaultScrollAnchor(.topLeading)
    .background(Look.panel)
    .clipShape(.rect(cornerRadius: 8))
    .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(Look.hair) }
  }

  private var width: CGFloat { table.columns.reduce(0) { $0 + $1.width } }

  private var header: some View {
    HStack(spacing: 0) {
      ForEach(table.columns) { column in
        HStack(spacing: 5) {
          Text(column.key).foregroundStyle(Look.ink2)
          if column.isNew {
            Text("new")
              .font(.system(size: 9, weight: .bold))
              .foregroundStyle(Look.green)
              .padding(.horizontal, 4)
              .padding(.vertical, 1)
              .background(Look.green.opacity(0.1), in: .rect(cornerRadius: 4))
          }
        }
        .lineLimit(1)
        .padding(.horizontal, 9)
        .frame(width: column.width, alignment: .leading)
      }
    }
    .font(.system(size: 11, weight: .medium))
    .frame(height: Self.height)
    .frame(minWidth: width, maxWidth: .infinity, alignment: .leading)
    .background(Look.ground)
  }

  private func line(_ row: Row, isEven: Bool) -> some View {
    let isChosen = chosen?.isSame(row) ?? false
    return Button {
      choose(isChosen ? nil : row)
    } label: {
      HStack(spacing: 0) {
        ForEach(table.columns) { column in
          let text = RowTable.text(row, column.key)
          Text(text)
            .lineLimit(1)
            .help(text)
            .padding(.horizontal, 9)
            .frame(width: column.width, alignment: .leading)
        }
      }
      .font(.system(size: 12).monospacedDigit())
      .frame(height: Self.height)
      .frame(minWidth: width, maxWidth: .infinity, alignment: .leading)
      .background(
        isChosen ? Color(hex: 0xF2641A).opacity(0.14) : isEven ? .clear : Look.ground.opacity(0.6)
      )
      .contentShape(.rect)
    }
    .buttonStyle(.plain)
    .accessibilityElement(children: .combine)
    .accessibilityAddTraits(isChosen ? .isSelected : [])
  }
}
