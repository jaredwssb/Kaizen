import SwiftUI
import UniformTypeIdentifiers

private struct LookFile: FileDocument {
  static let readableContentTypes = [UTType.json]
  var values: [String: Int]

  init(_ values: [String: Int]) { self.values = values }
  init(configuration: ReadConfiguration) throws {
    values = try JSONDecoder().decode(
      [String: Int].self, from: configuration.file.regularFileContents ?? Data())
  }

  func fileWrapper(configuration: WriteConfiguration) throws -> FileWrapper {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
    return FileWrapper(regularFileWithContents: try encoder.encode(values))
  }
}

// These settings travel with a Kaizen build, independently of Fuji custom slots.
struct KaizenLooks: View {
  @Environment(\.dismiss) private var dismiss
  @State private var values = [String: Int]()
  @State private var exporting = false
  @State private var error: String?
  private let key = "kaizen.halation.v1"

  var body: some View {
    NavigationStack {
      Form {
        Section {
          ForEach(values.keys.sorted(), id: \.self) { name in
            VStack {
              HStack {
                Text(name)
                Spacer()
                Text("\(values[name, default: 0])%").monospacedDigit().foregroundStyle(.secondary)
              }
              Slider(
                value: Binding(
                  get: { Double(values[name, default: 0]) },
                  set: { values[name] = Int($0) }),
                in: 0...100, step: 1,
                onEditingChanged: { editing in
                  if !editing { UserDefaults.standard.set(values, forKey: key) }
                }
              ).accessibilityLabel(name)
            }
          }
        } header: {
          Text("Halation")
        } footer: {
          Text("Warm light around bright edges in JPEGs. Grain follows ISO automatically. Export the settings for your next Kaizen build.")
        }
        Button("Export looks…") { exporting = true }.disabled(values.isEmpty)
        if let error { Text(error).foregroundStyle(.orange) }
      }
      .formStyle(.grouped)
      .navigationTitle("Kaizen looks")
      .toolbar { Button("Done") { dismiss() } }
      .onAppear {
        guard values.isEmpty else { return }
        do {
          guard let url = Bundle.main.url(forResource: "kaizen-looks", withExtension: "json")
          else { throw CocoaError(.fileNoSuchFile) }
          let defaults = try JSONDecoder().decode([String: Int].self, from: Data(contentsOf: url))
          let saved = UserDefaults.standard.dictionary(forKey: key) as? [String: Int] ?? [:]
          values = defaults.merging(saved.filter { defaults[$0.key] != nil && (0...100).contains($0.value) }) { _, new in new }
        } catch { self.error = error.localizedDescription }
      }
      .onDisappear { if !values.isEmpty { UserDefaults.standard.set(values, forKey: key) } }
      .fileExporter(isPresented: $exporting, document: LookFile(values), contentType: .json,
                    defaultFilename: "kaizen-looks.json") { result in
        if case .failure(let failure) = result { error = failure.localizedDescription }
      }
    }
    #if os(macOS)
      .frame(minWidth: 420, minHeight: 560)
    #endif
  }
}
