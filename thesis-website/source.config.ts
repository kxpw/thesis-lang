import { defineConfig, defineDocs } from "fumadocs-mdx/config";
import { thesisLanguage } from "./src/lib/thesis-language";

export const { docs, meta } = defineDocs({ dir: "content/docs" });

export default defineConfig({
  mdxOptions: { rehypeCodeOptions: { langs: [thesisLanguage], themes: { light: "github-light", dark: "github-dark-default" } } },
});
