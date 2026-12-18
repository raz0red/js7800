const TerserPlugin = require('terser-webpack-plugin');
const path = require('path');
const fs = require('fs');
const webpack = require('webpack');
const d = new Date(), p = (v) => String(v).padStart(2, '0');
const SITE_BUILD = `${p(d.getUTCFullYear() % 100)}${p(d.getUTCMonth() + 1)}${p(d.getUTCDate())}.${p(d.getUTCHours())}${p(d.getUTCMinutes())}`;

module.exports = {
  entry: {
    "site.min": "./site/src/js/site.js"
  },
  devtool: "source-map",
  output: {
    filename: '[name].js',
    path: path.resolve(__dirname, 'dist'),
    library: 'site',
    libraryTarget: 'umd',
    umdNamedDefine: true
  },
  module: {
    rules: [
      {
        test: /\.css$/i,
        use: ['style-loader', 'css-loader'],
      },
      {
        test: /\.(rom)$/i,
        use: [
          {
            loader: 'url-loader',
          },
        ],
      },
      {
        test: /\.(png|jp(e*)g|svg|gif)$/,
        use: [{
          loader: 'url-loader',
          options: {
            limit: 8192, // Convert images < 8kb to base64 strings
            name: 'images/[hash]-[name].[ext]'
          }
        }]
      }
    ],
  },
  optimization: {
    minimize: true,
    minimizer: [
      new TerserPlugin({
        test: /\.min\.js$/
      }),
    ]
  },
  devServer: {
    contentBase: path.join(__dirname, 'deploy'),
    publicPath: '/js/',
    compress: true,
    port: 8000
  },
  plugins: [
    new webpack.DefinePlugin({ __SITE_BUILD__: JSON.stringify(SITE_BUILD) }),
    {
      apply: compiler => {
        compiler.hooks.afterEmit.tap('AfterEmitPlugin', () => {
          let src = path.resolve(__dirname, 'dist/site.min.js');
          let dst = path.resolve(__dirname, 'deploy/js/site.min.js');
          fs.copyFile(src, dst,
            err => {
              if (!err) {
                console.log("Copied to site: " + src);
              } else {
                throw "Failed copy to site: " + src
              }
            });
        });
      }
    }
  ]
};
